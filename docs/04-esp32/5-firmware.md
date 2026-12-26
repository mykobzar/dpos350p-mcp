# How do I put the firmware on the module the first time?

This page covers the first write of the module firmware over the XIAO's own USB, on the bench, before the module goes
into the device. There are three ways: a browser page, one `esptool` command, or your own build. It is for the module
fitter.

**Needs:** the XIAO ESP32-C5 on the bench with a USB-C data cable; a PC.

The released firmware is version **0.16.0**. It holds no password: you choose the protection at the first setup
([Wi-Fi setup](6-wifi-setup.md)).

> **Warning.** Write the firmware **before** the module is wired into the device. Once the module is inside a closed
> case, its USB port is not reachable.

## Way A: the browser page

No program is installed on the PC. The page works in **Chrome, Edge or Opera on a PC** (Windows, macOS, Linux,
ChromeOS); these browsers can talk to a USB serial port. Firefox, Safari and the browsers of phones cannot: use way B.

1. Connect the bare board to the PC with the USB-C cable. Close every program that may hold its port (a serial
   monitor, the Arduino IDE, ESP-IDF).
2. Open **<https://mykobzar.github.io/dpos350p-mcp/esp/>**.
3. Press **Choose the port and write**.
4. The browser shows a list of ports. Choose **USB JTAG/serial debug unit** and press "Connect".
5. Wait for the green box: `Done: firmware 0.16.0 is written and checked. The module has been restarted.` Do not
   unplug the cable before it appears.
6. Go on with the first setup: [Wi-Fi setup](6-wifi-setup.md).

What the page does before it writes anything:

| Check | If it fails |
|---|---|
| each downloaded file has the sha256 of the release ([`release/SHA256SUMS`](../../release/SHA256SUMS)) | it stops; nothing is sent to the board |
| the chip is an ESP32-C5 | it stops; nothing is written |
| the flash memory is 8 MB or more | it stops; nothing is written |

Then it writes the four files of the table below to their places, unchanged, and compares a checksum of every written
area with the one the chip computes.

The write keeps the settings stored in the module: the settings area `nvs` is not touched. This is right for a new
board and for an update of a module whose USB you can reach.

To erase everything instead, open "Forgot the module password: erase everything" on the page and tick **Erase
everything before the write**; the button then reads "Choose the port, erase everything and write". The whole flash
memory is erased first: the stored Wi-Fi network and both passwords are gone, and the module starts as one that was
never set up ([Wi-Fi setup](6-wifi-setup.md#the-module-password-is-forgotten)).

If the board does not appear in the list or does not answer:

- try another USB cable (a charge-only cable shows no port) and another USB port of the PC;
- open "If the board does not appear or does not answer" on the page and tick "Show every serial port in the
  browser's list";
- put the board into its download mode by hand: unplug the cable, hold the board's **BOOT** button, plug the cable
  in, release the button; then press the button of the page again.

A write that was interrupted does no lasting harm: the part of the chip that receives a firmware is in its ROM and
cannot be overwritten. Connect the board again, by the BOOT button if needed, and write once more.

## Way B: one esptool command

For a browser without USB serial ports. It needs Python 3 on the PC.

1. Get the four files: from [`release/esp/`](../../release/esp/) of this repository, or from the links on the
   [browser page](https://mykobzar.github.io/dpos350p-mcp/esp/). Check the copy in the repository:
   ```sh
   cd release && sha256sum -c SHA256SUMS
   ```
   Expected: every line ends with `OK`.
2. Install Espressif's tool and write the files, from the folder that holds them:
   ```sh
   python -m pip install esptool
   python -m esptool --chip esp32c5 write-flash 0x2000 bootloader.bin 0x8000 partition-table.bin \
          0xf000 ota_data_initial.bin 0x20000 dposesp.bin
   ```
   Expected: `Hash of data verified.` after each file.

esptool finds the port by itself. If the PC has several serial devices, name the board's port with `--port`, for
example `--port COM5` on Windows or `--port /dev/ttyACM0` on Linux. `--chip esp32c5` makes esptool refuse any other
chip.

To erase everything first (the same as "Erase everything before the write" of the page), run this before the write:

```sh
python -m esptool --chip esp32c5 erase-flash
```

## The released files

In [`release/esp/`](../../release/esp/); their sha256 are in [`release/SHA256SUMS`](../../release/SHA256SUMS).

| File | Place in the flash | Bytes | What |
|---|---|---|---|
| `bootloader.bin` | `0x2000` | 21 840 | the module's own boot loader |
| `partition-table.bin` | `0x8000` | 3 072 | the partition table (layout below) |
| `ota_data_initial.bin` | `0xF000` | 8 192 | says that firmware slot A starts |
| `dposesp.bin` | `0x20000` | 1 236 112 | the module firmware 0.16.0 |
| `release.json` | — | — | the record of the release build: source commit, ESP-IDF version, build command, the sha256 of every file |
| `flasher_args.json` | — | — | the places of the files, as ESP-IDF wrote them for this build |

The boot loader of the ESP32-C5 is at `0x2000`, not at `0x0` or `0x1000` as on other ESP32 chips.

The release was built twice, in two folders, from a clean copy of the source; both builds gave the same four files,
byte for byte (`release.json`, `two_builds`).

## Flash layout (8 MB)

From [`mcpscope/esp/partitions_8mb.csv`](../../mcpscope/esp/partitions_8mb.csv):

| Partition | Offset | Size | Use |
|---|---|---|---|
| nvs | `0x9000` | 24 KB | settings: home network, module passwords, fan |
| otadata | `0xF000` | 8 KB | which app slot boots |
| phy_init | `0x11000` | 4 KB | radio calibration data |
| ota_0 | `0x20000` | 3 MB | firmware slot A |
| ota_1 | `0x320000` | 3 MB | firmware slot B |
| coredump | `0x620000` | 256 KB | crash dump (`/api/coredump`) |
| storage | `0x660000` | 1.6 MB | reserved; the module stores nothing about the device |

The module has its own boot loader and two app slots. The update through the loader or over Wi-Fi replaces only an
app slot ([Update the module firmware](7-update.md)).

> **Warning.** The partition table and the ESP's own boot loader can be changed **only over the XIAO's own USB**,
> never over the air.

Rollback is enabled in the boot loader (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`): a new image that is not confirmed
returns to the previous one.

Never flash eFuses: nothing here needs it.

## Way C: build it yourself

For anyone who changes the firmware, or wants to see that the released files come from the source.

**Needs:** a Linux PC.

| What | Version | Why |
|---|---|---|
| ESP-IDF | **v5.5.6 exactly** | ESP-IDF 5.4 supports the ESP32-C5 only as a preview target. The pin check (`check/check_lines.py`) refuses any other IDF version, because the safety of the lines depends on how this version's drivers touch pins |
| managed component | `espressif/mdns` **1.15.1** | pinned in `main/idf_component.yml` |
| `gcc` on the PC | any recent | for the model tests |
| Python 3 | any recent | for the pin-check scripts and the PC tools |

`build.sh` looks for ESP-IDF in `$IDF_DIR`, default `~/esp/esp-idf-v5.5`.

```sh
cd mcpscope/esp
./build.sh c5          # XIAO ESP32-C5 → build_c5/dposesp.bin
```

Expected: ESP-IDF's normal build output, ending with the binary size. Output in `build_c5/`: `dposesp.bin`,
`dposesp.elf`, `bootloader/bootloader.bin`, `partition_table/partition-table.bin`, `ota_data_initial.bin`, and
`flasher_args.json` with the place of each file.

The build needs no password file: the source holds no password. It is reproducible
(`CONFIG_APP_REPRODUCIBLE_BUILD=y`: no date, time or paths in the image). The command, the ESP-IDF commit and the
tool versions of the release build are recorded in `release/esp/release.json`.

To see that the released files come from this source, run the release procedure on a commit of this repository:

```sh
python3 mcpscope/tools/release/build_release.py --commit HEAD --work /abs/new-empty-folder --out /abs/new-folder
```

It takes `mcpscope/esp` of that commit, builds it twice in two different folders with ESP-IDF v5.5.6 and compares the
results. Expected: `RESULT: four sha256 equal in both builds`, and the four sha256 it prints are those of
[`release/SHA256SUMS`](../../release/SHA256SUMS). Details: [`mcpscope/tools/release/README.md`](../../mcpscope/tools/release/README.md).

If it fails: `build.sh` stops with exit code 3 and a message starting with `REFUSED: sdkconfig.c5 differs from …` when
an existing `sdkconfig.c5` disagrees with the `sdkconfig.defaults*` files. Delete `sdkconfig.c5` and build again. This
stops a build with stale settings.

Build flag `UPD_WIFI_APPLY` (1 in the release): allows applying a module update over Wi-Fi **without** the on-screen
question, but only while the CPU has not sent a valid frame for 60 s. Build with `-D UPD_WIFI_APPLY=0` (for example
`IDF_FLAGS="-D UPD_WIFI_APPLY=0" ./build.sh c5`) to remove this path; then every module update needs the on-screen
question of the loader ([Update the module firmware](7-update.md)).

> **Before your own build goes to a module that is wired into a device, run the checks in
> [Check the module](8-verification.md).** The installers refuse an image without a pin-check record that says `pass`.

Write your own build to a bare board with ESP-IDF:

```sh
cd mcpscope/esp
. ~/esp/esp-idf-v5.5/export.sh
idf.py -B build_c5 -D SDKCONFIG=sdkconfig.c5 -p /dev/ttyACM0 flash     # the port name depends on your PC
idf.py -B build_c5 -D SDKCONFIG=sdkconfig.c5 -p /dev/ttyACM0 monitor   # optional: watch the log (Ctrl-] to quit)
```

The console is the chip's built-in USB-Serial/JTAG (`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG`).

Next: [Wi-Fi setup](6-wifi-setup.md), then [Wiring](3-wiring.md) to fit the module.
