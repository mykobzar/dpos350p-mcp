# Prebuilt files

For anyone who owns the device: the files that let you install the stack without the ARM toolchain and without a Gowin
licence (the FPGA designs can only be built with Gowin EDA), and the ESP module firmware without ESP-IDF. The loader,
the apps and the FPGA designs are byte-identical to the builds running on the test unit (stock firmware 2025-06-19).
State as of 2026-12-26.

> **Warning.** Verified on one unit only. Read [docs/01-overview/safety.md](../docs/01-overview/safety.md) before you
> install anything.

Nothing here is a FNIRSI file. You still need your own official update file `DPOS350P-FNIRSI-2025619.iso`: stage 0 is
applied to it on your PC ([docs/02-install/3-stage0.md](../docs/02-install/3-stage0.md)). The patched `.iso` is never
shipped.

## The starter pack

For a first install, the loader and the app Service come as one zip archive, `dpos350p-starter-3.1.0.zip`, whose
content you copy to the top level of the device disk: `DPOSMCP.BIN`, `apps/SERVICE/` and the text `STARTER.TXT`. Its
files are the files of this folder, byte for byte. The archive is not kept in the repository:

- download it from step 3 of the [browser page](https://mykobzar.github.io/dpos350p-mcp/), which also shows its sha256;
- or build it yourself: `python3 tools/mk_starter_pack.py --out-dir /abs/folder`. The bytes of the archive depend
  only on the files in it, so its sha256 is the one the page shows. The tool refuses to build if a file differs from
  `SHA256SUMS`.

How to copy it and what the device shows: [docs/02-install/4-loader.md](../docs/02-install/4-loader.md).

## Check the files

```sh
cd release && sha256sum -c SHA256SUMS
```

Expected: every line ends with `OK`. If one does not, do not install that file.

## Files

| File | What | Version and size | Install as | Docs |
|---|---|---|---|---|
| `stage0/loader.bin` | stage-0 code (the project's own code, 484 bytes, fits the 4 KB gap in the image); `tools/make_stage0_iso.py` writes it into a copy of your `.iso` | sha256 `c380a06af0f337dc68e6c64ebf84b4663d15273ccaa49c69518bd37d46215fcf` | not copied to the device; used on the PC | [docs/02-install/3-stage0.md](../docs/02-install/3-stage0.md) |
| `stage0/DPOSMCP-dummy.BIN` | test program for the stage-0 emulation only | sha256 `31359571b43f1442a10c9c63b23e3ed6721ee69d3e69340cb2859b086fb92021`, 344 bytes | not copied to the device; `tools/make_stage0_iso.py` uses it in place on the PC | [docs/02-install/3-stage0.md](../docs/02-install/3-stage0.md) |
| `loader/DPOSMCP.BIN` | the loader | 3.1.0, build string `mcpscope-ldr71`, 146 408 bytes, sha256 `b898ab42102725d77778c1aabfacf73ccc05b41fbf73dec72dd5f6cc066d12ff`; same sha256 as `mcpscope/ref/l71/SHA256SUMS`. Previous published versions: 3.0.0 (142 848 bytes, sha256 `9d3e69cb4d8d68831f856606855769fa3036b826f0d69cf3aefa5d41b546f2a8`), 2.6.0 (90 772 bytes, sha256 `05b0195f9b685f89895306d426e6b47b5f543a488d79132100261f94f4e98855`) | `/DPOSMCP.BIN` in the disk root (in the starter pack) | [docs/02-install/4-loader.md](../docs/02-install/4-loader.md) |
| `C1TEST/` (`APP.BIN`, `APP.INF`, `ICON.565`, `FPGA/0000F2FA.FPG`) | the scope app folder | app 0.2.0 (`APP.BIN` 269 168 bytes), FPGA design FAST `0xF2FA`, menu icon `ICON.565`; program, design and `ICON.565` hashes as in `mcpscope/ref/p10b/pkg/FILES_FOR_DEVICE.sha256`; `APP.INF`, `ABOUT.TXT`, `ICON.A4` (loader 3.0.0 menu fields): `SHA256SUMS` | `/apps/C1TEST/` | [docs/05-scope](../docs/05-scope/README.md) |
| `RADIO/` (`APP.BIN`, `APP.INF`, `ICON.565`, `FPGA/0000F60{1,2,3}.FPG`) | the RADIO app folder; **GPL-2.0** (see [radio/LICENSE](../radio/LICENSE)), sources in `radio/` | app 0.1.0 (`APP.BIN` 550 068 bytes), default FPGA design `0xF603`; program, design and `ICON.565` hashes as in `radio/common/pkg/FILES_FOR_DEVICE.sha256`; `APP.INF`, `ABOUT.TXT`, `ICON.A4`: `SHA256SUMS` | `/apps/RADIO/` | [docs/07-radio](../docs/07-radio/README.md) |
| `SERVICE/` (`APP.BIN`, `APP.INF`, `ICON.565`) | the Service app folder | app 1.0 (`APP.BIN` 204 128 bytes), no FPGA design of its own | `/apps/SERVICE/` (in the starter pack) | [docs/03-loader/service.md](../docs/03-loader/service.md) |
| `variants/` (`STAGE0.BIN`, `MCP10.BIN`, `LCR.BIN`, `*.INF`, `*.565`, `variants.json`) | the project's own parts of the folders "Factory + MCP10" and "Factory + LCR meter": the stage 0 of the variants, the two app programs with the firmware signature words left empty, their `APP.INF` and icons, the sha256 of the two archives. No byte of the factory firmware | `STAGE0.BIN` 388 bytes, `MCP10.BIN` 86 936 bytes, `LCR.BIN` 46 512 bytes | not copied to the device as they are; the [page "Add a program"](https://mykobzar.github.io/dpos350p-mcp/apps/) makes the folders from them and your official update file | [docs/03-loader/add-a-program.md](../docs/03-loader/add-a-program.md) |

## The ESP module firmware

`esp/` holds the release build of the module firmware 0.16.0 for the Seeed XIAO ESP32-C5: four files that are written
to the board over its own USB, before the board is wired into the device.

- Write them from the [browser page](https://mykobzar.github.io/dpos350p-mcp/esp/) (Chrome, Edge or Opera; nothing is
  installed), or with one `esptool` command: [docs/04-esp32/5-firmware.md](../docs/04-esp32/5-firmware.md).
- The page downloads these same files from the project's site, where the publication copies them
  (`tools/mk_esp_site.py`), and writes them only if their sha256 are the ones of `SHA256SUMS`.
- The firmware holds no password. The module password is chosen at the first setup:
  [docs/04-esp32/6-wifi-setup.md](../docs/04-esp32/6-wifi-setup.md).
- Where it comes from: `esp/release.json` records the source commit, ESP-IDF v5.5.6 at its commit, the tool versions,
  the build command and the sha256 of every file. The build was made twice, in two folders, from a clean copy of the
  source, and both gave the same files. To build it yourself:
  [docs/04-esp32/5-firmware.md](../docs/04-esp32/5-firmware.md#way-c-build-it-yourself).

| File | Place in the module's flash | Size | sha256 |
|---|---|---|---|
| `esp/bootloader.bin` | `0x2000` | 21 840 bytes | `abacf00b3c9aa7eb98bb9506652f48747d30f0eb4c6afacb0cdd62e0c607f7c6` |
| `esp/partition-table.bin` | `0x8000` | 3 072 bytes | `28d020e467607bd3b6bd9cade7380381986d465a8c33cfa8414ede928e156a26` |
| `esp/ota_data_initial.bin` | `0xF000` | 8 192 bytes | `7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f` |
| `esp/dposesp.bin` | `0x20000` | 1 236 112 bytes | `f0071b6047292fb92288c3ce77c2bbaa8bfa3b12dadd375bd45fca813ef84c80` |
| `esp/flasher_args.json` | not written | — | the places above, as ESP-IDF wrote them for this build |
| `esp/release.json` | not written | — | the record of the build |

## Notes

- `C1TEST` and `RADIO` need the **ESP module** ([docs/04-esp32](../docs/04-esp32/README.md)): the loader loads an
  app's FPGA
  design through it. Without the module only "Standard" and apps without their own design, such as Service, can run.
- `RADIO/APP.INF` also lists the designs `0xF601` and `0xF602`. They are not the default and the app refuses them; the
  files are included so that the folder matches its `APP.INF`.
- `C1TEST` and `RADIO` read this device's calibration from the disk if it is there (`cal=optional` in `APP.INF`). No
  calibration
  file is included: a calibration belongs to one unit only. See
  [docs/05-scope/calibration.md](../docs/05-scope/calibration.md).
- Update app folders with the installer: it checks sizes and CRCs from `APP.INF`, writes `*.new` files first,
  replaces `APP.INF` last and keeps the replaced files on the PC. A first install can also be a plain copy through
  "USB connect"; the loader starts an app only if its program matches `APP.INF`. See
  [docs/03-loader/apps.md](../docs/03-loader/apps.md).
