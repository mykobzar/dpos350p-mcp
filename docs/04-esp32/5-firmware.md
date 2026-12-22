# How do I build the module firmware and flash it the first time?

This page covers the tools, the passwords file, the build, the module's flash layout and the first flash over the
XIAO's own USB, on the bench, before the module goes into the device. It is for the module fitter.

**Needs:** a Linux PC; the XIAO ESP32-C5 on the bench with a USB cable.

Source: [`mcpscope/esp/`](../../mcpscope/esp/), version **0.15.0** (`PROJECT_VER` in `mcpscope/esp/CMakeLists.txt`).

## Prerequisites

| What | Version | Why |
|---|---|---|
| ESP-IDF | **v5.5.6 exactly** | ESP-IDF 5.4 supports the ESP32-C5 only as a preview target. The pin check (`check/check_lines.py`) refuses any other IDF version, because the safety of the lines depends on how this version's drivers touch pins |
| managed component | `espressif/mdns` **1.15.1** | pinned in `main/idf_component.yml` |
| `gcc` on the PC | any recent | for the model tests |
| Python 3 | any recent | for the pin-check scripts and the PC tools |

`build.sh` looks for ESP-IDF in `$IDF_DIR`, default `~/esp/esp-idf-v5.5` (for the S3 board: `~/esp/esp-idf`).

## 1. Set the passwords: `secrets.h`

The firmware compiles its passwords in. They are not in the repository.

```sh
cd mcpscope/esp
cp main/secrets.h.example main/secrets.h
```

Edit `main/secrets.h` and set three values:

| Setting | Meaning |
|---|---|
| `SECRET_AP_PASS` | password of the module's own setup access point (WPA2, 8–63 characters) |
| `SECRET_ADMIN_USER` | user name for the module's HTTP control (default `admin`) |
| `SECRET_ADMIN_PASS` | password for HTTP control and for the TCP 5350 link (`DPOSAUTH <password>`) |

> **Warning.** `main/secrets.h` is in `.gitignore`. Never commit it and never paste it into logs.

The access-point password can be changed later without rebuilding ([Wi-Fi setup](6-wifi-setup.md#path-b-through-the-device-usb-and-the-loader)).

Because the passwords are compiled in, **your image will not have the same SHA-256 as the reference build**, even from
the same source. The build is otherwise reproducible (`CONFIG_APP_REPRODUCIBLE_BUILD=y`: no date, time or paths in the
image; a rebuild from a clean copy of the source gives identical hashes for all five output files).

## 2. Build

```sh
cd mcpscope/esp
./build.sh c5          # XIAO ESP32-C5 → build_c5/dposesp.bin
```

Expected: ESP-IDF's normal build output, ending with the binary size. Output in `build_c5/`: `dposesp.bin`,
`dposesp.elf`, `bootloader/bootloader.bin`, `partition_table/partition-table.bin`, `ota_data_initial.bin`. The 0.15.0
image is **1 196 448 bytes**.

If it fails: `build.sh` stops with exit code 3 and a message starting with `REFUSED: sdkconfig.c5 differs from …` when
an existing `sdkconfig.c5` disagrees with the `sdkconfig.defaults*` files. Delete `sdkconfig.c5` and build again. This
stops a build with stale settings.

Other targets 🟡 (never installed in a device):

- `./build.sh s3`: the ESP32-S3 board, 4 MB layout;
- `./build.sh c5p`: Wi-Fi and lwIP buffers in PSRAM.

Build flag `UPD_WIFI_APPLY` (default 1): allows applying a module update over Wi-Fi **without** the on-screen question,
but only while the CPU has not sent a valid frame for 60 s. Build with `-D UPD_WIFI_APPLY=0` (for example
`IDF_FLAGS="-D UPD_WIFI_APPLY=0" ./build.sh c5`) to remove this path; then every module update needs the on-screen
question of the loader ([Update the module firmware](7-update.md)).

> **Before installing a build on a device, run the checks in [Check the module](8-verification.md).** The installers
> refuse an image without a pin-check record that says `pass`.

## Flash layout (8 MB)

From [`mcpscope/esp/partitions_8mb.csv`](../../mcpscope/esp/partitions_8mb.csv):

| Partition | Offset | Size | Use |
|---|---|---|---|
| nvs | `0x9000` | 24 KB | settings: home network, fan, access-point password |
| otadata | `0xF000` | 8 KB | which app slot boots |
| phy_init | `0x11000` | 4 KB | radio calibration data |
| ota_0 | `0x20000` | 3 MB | firmware slot A |
| ota_1 | `0x320000` | 3 MB | firmware slot B |
| coredump | `0x620000` | 256 KB | crash dump (`/api/coredump`) |
| storage | `0x660000` | 1.6 MB | reserved; the module stores nothing about the device |

The module has its own boot loader and two app slots. The update tools replace only the app slot.

> **Warning.** The partition table and the ESP's own boot loader can be changed **only over the XIAO's own USB**,
> never over the air. Once the module is inside a closed case, that USB port is not reachable.

Rollback is enabled in the boot loader (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`): a new image that is not confirmed
returns to the previous one.

## 3. First flash on the bench

Do this **before** the module goes into the device. The usual ESP-IDF commands 🟡 (the exact command used for the test
unit was not recorded):

```sh
cd mcpscope/esp
. ~/esp/esp-idf-v5.5/export.sh
idf.py -B build_c5 -D SDKCONFIG=sdkconfig.c5 -p /dev/ttyACM0 flash     # the port name depends on your PC
idf.py -B build_c5 -D SDKCONFIG=sdkconfig.c5 -p /dev/ttyACM0 monitor   # optional: watch the log (Ctrl-] to quit)
```

This writes the ESP boot loader, the 8 MB partition table, `otadata` and the app. The console is the chip's built-in
USB-Serial/JTAG (`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG`).

Expected in the log: a start-up line with the version `0.15.0`, the reset reason and the running partition.

Never flash eFuses: nothing here needs it.

## 4. Check on the bench

1. Set the home network ([Wi-Fi setup](6-wifi-setup.md), path A). Expected: the module joins it.
2. Request the status without a password:
   ```sh
   curl -i http://dpos-esp/api/status
   ```
   Expected: `401` with the header `WWW-Authenticate: Basic realm="dpos-esp"`.
3. Request it with the password:
   ```sh
   curl -u admin:<admin password> http://dpos-esp/api/status
   ```
   Expected: JSON with `"version":"0.15.0"`.

If `dpos-esp` does not resolve on your network, use `dpos-esp.local` or the module's address.

Next: [Wiring](3-wiring.md) to fit the module, then [Wi-Fi setup](6-wifi-setup.md).
