# Third-party components

For everyone who uses or redistributes this repository: which parts come from others, under which licence, and what
you must get yourself.

The project's own code and documentation are MIT (see [LICENSE](LICENSE)); `radio/` is GPL-2.0 (see
[radio/LICENSE](radio/LICENSE)). The components below are the exceptions. Each keeps its own licence. The list was made
by checking every copied file for licence headers.

## Included

| Component | Version | Licence | Where | Source / check |
|---|---|---|---|---|
| **FatFs** (ChaN) | R0.16 + ChaN's published patches 1 and 2 (`ff16p1.diff`, `ff16p2.diff`) | FatFs licence (BSD-style, 1 clause), `LICENSE.txt` beside the files | `mcpscope/tools/c1/app/ff/` (app disk access) | https://elm-chan.org/fsw/ff/arc/ff16.zip, archive sha256 `99f7dc1f7e095356e4a9e3dbe29959090d8b948afe2bbc5441e52fdf4b85449e`; file hashes in `mcpscope/tools/c1/app/ff/SOURCE.md` |
| **FatFs** (ChaN) | R0.13c, unchanged | FatFs licence, `LICENSE.txt` beside the files | `mcpscope/tools/l0/third_party/fatfs-r0.13c/` (PC-only model of the stock firmware's file system, used by the loader tests) | http://elm-chan.org/fsw/ff/arc/ff13c.zip, archive sha256 `39feb00dced8585d0ec8f1f6acf47a2ae3ea4123c077a4c0f310b303e89ec391`; `SOURCE.md` beside the files |
| **TJpgDec** (ChaN) | R0.03 (2021) | ChaN's free licence (notice kept in `tjpgd.c`) | `radio/common/app/dabmode/third_party/tjpgd/` | http://elm-chan.org/fsw/tjpgd/, `tjpgd3.zip`; details and hashes in [docs/07-radio/third-party.md](docs/07-radio/third-party.md) |
| **faad2** | tag `2.11.4` (commit `e8e76f0a44db45aed773a3f62fe35a63c867a738`), unchanged | GPL-2.0-or-later (`radio/dab/aac/faad2/COPYING`) | `radio/dab/aac/faad2/` | https://github.com/knik0/faad2; per-file sha256 in `radio/dab/aac/faad2/SHA256SUMS`; see [docs/07-radio/third-party.md](docs/07-radio/third-party.md) |
| **Terminus Font** (Dimitar Toshkov Zhekov) | as shipped in Debian `console-setup` (`Lat15-TerminusBold32x16.psf.gz`; `Uni2-TerminusBold32x16`, `Uni2-TerminusBold24x12` for RADIO) | SIL Open Font License 1.1, Reserved Font Name "Terminus Font" | glyph bitmaps converted to C tables: `mcpscope/tools/c1/app/core/font.h`, `radio/common/app/core/font.h`, `radio/common/app/ui/font_m.h`, `font_s.h` | licence and copyright notice: [third_party/OFL-1.1-Terminus.txt](third_party/OFL-1.1-Terminus.txt) (also `radio/third_party/OFL-1.1-Terminus.txt`) |
| **Ubuntu Condensed derivative FNR-U**, a Modified Version of Ubuntu Condensed Regular (Copyright 2010, 2011 Canonical Ltd.) | 6 raster sizes | Ubuntu Font Licence 1.0, full text `Ubuntu-LICENCE.txt` beside the files | `mcpscope/tools/service/app/fnui/fonts/` (screens of the Service app) | what was changed: `LICENCE.md` beside the files |
| **Ubuntu Condensed derivative FNR-U** (the same Modified Version of Ubuntu Condensed Regular) | 3 raster sizes (15, 17, 20 px) | Ubuntu Font Licence 1.0, full text `Ubuntu-LICENCE.txt` beside the files | `mcpscope/loader/src/fnui/fonts/` (screens of the loader 3.0.0; the glyphs are part of `release/loader/DPOSMCP.BIN`) | what was changed: `LICENCE.md` beside the files; the arrow drawings there are the project's own |
| **esptool-js** (Espressif), single-file browser build; it contains **pako** 2.1.0, **atob-lite** 2.0.0 and **esp-flasher-stub** 1.5.0 | 0.8.0, unchanged | Apache-2.0 (`LICENSE`); pako: MIT and Zlib; atob-lite: MIT; esp-flasher-stub: Apache-2.0 or MIT; the licence texts are beside the file | `web/esp/esptool-js/` (the browser page that writes the ESP module firmware) | https://registry.npmjs.org/esptool-js/-/esptool-js-0.8.0.tgz (source: https://github.com/espressif/esptool-js, tag `v0.8.0`), archive sha256 `ee96f3a35bd8ac47e10cd8789c4060174c191620caa79a59694ffb456fa3c762`; `bundle.js` sha256 `63ad69922748e250fda9b1949609a96179c5bf6ede150988cfd5e6c3230bb852`; details in `web/esp/esptool-js/SOURCE.md` |
| GW1N-9 EQ176 boundary-scan bit map and package pin list (facts) | — | facts derived from the Gowin BSDL file `gw1n_9c_eq176` and the Gowin pin list; no vendor file is included | `dpos350p/ref/agent_work/fpga_research/eq176_bsr.csv`, `eq176_pins.csv` (used by the FPGA pin check) | the BSDL and pin list are published by Gowin Semiconductor; get them from Gowin to re-check |

## Not included (you get them yourself)

| Component | Used by | Licence | Note |
|---|---|---|---|
| FNIRSI firmware / official update file `DPOS350P-FNIRSI-2025619.iso` | stage-0 patcher and checks | FNIRSI | never redistributed; the tools only check and patch your own copy |
| **doomgeneric** (DOOM engine) | `patch/doom/` (legacy DOOM port) | GPL-2.0 | https://github.com/ozkl/doomgeneric; `patch/doom/build.sh` takes it from `$DG`. A DOOM binary built from it is GPL-2.0 as a whole. **No game data** (`.WAD`) is included; the port reads `/doom/doom1.wad` from the device disk |
| Gowin EDA and its primitive simulation models (`prim_sim.v`) | FPGA builds and some benches | Gowin licence | needs a Gowin licence; path via `GOWIN_HOME`, `PRIM` |
| Arm GNU Toolchain 14.2.Rel1 | all ARM builds | its own | path via `ARM_TC` or `TC` |
| ESP-IDF v5.5.6 | ESP module firmware | its own | |
| Python packages (`mcp`, `numpy`, `pyusb`, `pyserial`, `pillow`, `matplotlib`, `unicorn`, `capstone`, `pytest`) | PC side and tests | their own | see `host/requirements.txt` |
| YosysHQ OSS CAD Suite (Icarus Verilog, Yosys, Apicula) | simulation benches and bitstream checks | their own | path via `IV` |

Projects used only as references for facts (no code copied) are credited in the [README](README.md#credits) and in
[docs/07-radio/third-party.md](docs/07-radio/third-party.md).
