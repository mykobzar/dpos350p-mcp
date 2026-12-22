# Third-party code and data in RADIO

Which third-party code and data RADIO contains or was checked against, with versions, licences and sums, and how to
verify the copies. For developers and for anyone who passes on a RADIO build.

**Licence of RADIO:** the app is GPL-2.0 as a whole, because it links faad2 (GPL-2.0-or-later). That covers `radio/`
of this repository: the app, the FM and DAB receivers, the FPGA design, the models and the tests. This licence is
separate from the rest of the repository. If you pass on an `APP.BIN`, pass on the complete source of `radio/` with it.

Every third-party component below is recorded with its source, version, licence and checksum.

## 1. Code that is part of the app

### faad2 (HE-AAC v2 decoder)

| | |
|---|---|
| Source | https://github.com/knik0/faad2 |
| Version | tag `2.11.4`, commit `e8e76f0a44db45aed773a3f62fe35a63c867a738` |
| Licence | GPL-2.0-or-later (`COPYING`, file headers; "Code from FAAD2 is copyright (c) Nero AG, www.nero.com") |
| In this repository | `radio/dab/aac/faad2/`: `libfaad/` (all `.c`/`.h`, `codebook/`), `include/`, `COPYING`, `README`, `AUTHORS`, `ChangeLog` |
| Changes | **none.** `radio/dab/aac/faad2/SHA256SUMS` lists the sha256 of each of the 105 files; the sha256 of that list is `6251ca21414c0af96f411ad6e3aae972ffa51681202751d1880bc939a89035b4`. Not copied: `frontend/`, `fuzz/`, `docs/`, build files |
| Glue code (GPL-2.0-or-later, links with faad2) | `radio/dab/aac/port/` (build configuration, stub libc headers, static memory arena, `memmove` / `qsort`), `aac_dab.[ch]` (wrapper with its own stack) |
| Build | `FIXED_POINT`, freestanding, no OS. Five faad2 files get one warning switched off each (listed in `radio/common/app/mk.sh` and `radio/dab/aac/mk.sh`); everything else is built with `-Werror` |

Check that the copy is unmodified:

```sh
git clone --depth 1 --branch 2.11.4 https://github.com/knik0/faad2.git /tmp/faad2-2.11.4
sha256sum radio/dab/aac/faad2/SHA256SUMS
cd /tmp/faad2-2.11.4 && sha256sum -c --quiet /abs/repo/radio/dab/aac/faad2/SHA256SUMS && echo OK
```

Expected: the first `sha256sum` prints `6251ca21…35b4`; the check prints `OK`.

The PC model (`radio/dab/model/`) calls an **unmodified upstream build** of the same faad2 tag through ctypes
(`libfaad_fixed.so`). Build it yourself from the clone above with CMake (`-DBUILD_SHARED_LIBS=ON -DFAAD_BUILD_CLI=OFF`).
It is not shipped.

### TJpgDec (JPEG decoder for the DAB+ slideshow)

| | |
|---|---|
| Source | http://elm-chan.org/fsw/tjpgd/, archive `tjpgd3.zip` (sha256 `052fe3efbc9a8be29f31597ad009c5b51a4f6905878eb28569e0ab3d46d0c013`) |
| Version | R0.03 |
| Licence | ChaN's own free licence: use, modify and redistribute for any purpose under your own responsibility; source redistributions must keep the copyright notice. Copyright (C) 2021, ChaN. The notice stays in `tjpgd.c` |
| In this repository | `radio/common/app/dabmode/third_party/tjpgd/`: `tjpgd.c` (sha256 `3a0091b6e1e6407f18633c17c19b5791b878d3ede4282005222bc41050e347a9`, unchanged), `tjpgd.h` (`12d7b17c55929224d878b2b801750e32d437ce58c89bc87bd3f5c6d4151337a2`, unchanged), `tjpgdcnf.h` (configuration file with two keys changed: `JD_FORMAT 1` for RGB565 output, `JD_FASTDECODE 1`; sha256 `3cfde560a5b13a217485d01e8179d6157e9baa774879ef4f12b18c4fe1163412`; original `c8a614b1…163fd6`) |
| Use | `dabmode/dabm_jpg.c` includes `tjpgd.c` and runs the `jd_decomp()` loop one MCU row per call, so a slide is decoded in small pieces. Baseline JPEG only; progressive JPEG and PNG slides are counted and skipped |

### Terminus Font (screen fonts)

| | |
|---|---|
| Source | Debian package `console-setup`: `Uni2-TerminusBold32x16.psf.gz` (sha256 `7923369ee8eac3e9d597f6e8a952ba205963a6354548e6ef2d17850b6781fdff`), `Uni2-TerminusBold24x12.psf.gz` (sha256 `3771f9698ef6a73984b8ffa703a4aed31b217f6db36b2d21d5fa1eb4ec0e5db7`) |
| Licence | SIL Open Font License 1.1. Copyright (c) 2010 Dimitar Toshkov Zhekov, Reserved Font Name "Terminus Font" |
| In this repository | `radio/common/app/ui/font_m.h`, `font_s.h`: the glyph bitmaps converted to C tables by `radio/common/app/ui/mkfont.py`, without changes to the glyphs. The OFL text and the copyright notice go with them (`radio/third_party/OFL-1.1-Terminus.txt`) |

### App core

`radio/common/app/core/` is a byte-for-byte copy of the app core of this repository
([core library](../08-develop/core-library.md)), frozen at one commit. It is this project's code, not third-party code.

## 2. Used only for cross-checking, not included

| Project | What was read | Version | Licence | Purpose |
|---|---|---|---|---|
| welle.io (https://github.com/AlbrechtL/welle.io) | `src/backend/charsets.cpp`, table `ebuLatinToUcs2[256]` (sha256 `4d3759606817bf7c88ca442c752cfc9a3b9003b18ec1919daba9844bb0c3903e`) | commit `e41842868bc47aed6e375e8e51c6a2910dd7fa3d` | GPL-2.0 | second, independent source for DAB character set 0. The table in RADIO is built from ETSI TS 101 756 V2.5.1 table C.2 |
| redsea (https://github.com/windytan/redsea) | `src/text/rdsstring.cc`, `codetable_G0` (sha256 `1050b811aef19275dbb32dba487a9abf8049b7e3e653cc20c0017830f8b37267`) | commit `b16943e17f6b954c87a70a35307691fc1bf5b735` | MIT (file header ISC) | one of two sources for the RDS character table E.1 compared by `radio/common/app/text/tools/mktab.py`; also a reference for the RT+ field layout and the syndrome table in the FM model. No redsea code is copied |

`mktab.py` regenerates `text_tab.h` from files you download yourself into `dl/` (the two files above and the ETSI
PDFs). RDS figure E.1 was read from NRSC-4 (1998), which may not be redistributed; it is not in this repository, and
the values taken from it are written out in `mktab.py`.

## 3. Standards used (not included)

ETSI EN 300 401 (DAB), TS 102 563 (DAB+), EN 301 234 (MOT), TS 102 980 (DL Plus), TS 101 756 (registered tables),
EN 50067 / NRSC-4 1998 (RDS), RDS Forum R06/040_1 (RT+). All of the DAB and DAB+ receiver code (sync, OFDM, Viterbi,
de-interleaving, RS, FIG, super-frame, PAD/MOT) and the FM/RDS receiver are this project's own code, written from these
documents.

## 4. Not included

- IQ recordings of broadcast stations and WAV files: they contain broadcast content and are large.
- Slideshow pictures received from stations (third-party copyright).
- Downloaded upstream trees (`dl/` folders) and their build outputs.

Back to: [RADIO](README.md)
