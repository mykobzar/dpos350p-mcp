# FatFs R0.16 (ChaN) + the author's patches 1 and 2 — third-party code

Project choice (2026-12-03): the app's disk code is FatFs (ChaN, R0.15 or newest) + our own SDC0 driver.
Project rule for third-party code: source, version, license and checksum are recorded below.

- Source: https://elm-chan.org/fsw/ff/arc/ff16.zip (newest as of 2026-12-03 per https://elm-chan.org/fsw/ff/archives.html),
  downloaded 2026-12-03; archive sha256 `99f7dc1f7e095356e4a9e3dbe29959090d8b948afe2bbc5441e52fdf4b85449e`.
  The archive and its unpacked contents are kept outside git.
- Patches by the FatFs author (page https://elm-chan.org/fsw/ff/patches.html, "Known Problems and Patches"), stored here:
  - `ff16p1.diff` (2025-09-13; smallest volume 64 sectors) sha256 `7996ddc3135f3d534a8153f7d75d587030e5c8551b003c3b7ee823ffb7fc64bf`;
  - `ff16p2.diff` (2026-07-10; CVE-2026-6682, -6683, -6687: corrupted FAT size field in the BPB, exFAT fields)
    sha256 `5cd39f1fc299f0f1dec9fa1ce544dc0bc048b2f6eb3b8161476ed20f9cf1e290`.
  Applied in order to the archive's `source/ff.c` (sha256 `dbeae3d7…0ef1e`; the archive has CRLF line ends — the patches were applied
  with the same line ends: `patch --binary`). No other changes.
- Files here (sha256):

| file | from | sha256 |
|---|---|---|
| `ff.c` | `source/ff.c` + patches 1, 2 | `2d6b991a6d2103b7a4f57ba4f6da350ef33c6ab9e4139e3026ec488fb5c16ff2` |
| `ff.h` | `source/ff.h` unmodified | `42920ae4d6080bfc2a72d92a9969b5e94eeaff070e5e71d90da9ab6d7d8e158e` |
| `diskio.h` | `source/diskio.h` unmodified | `1c2b29f53e061c55d43b2e412c3a61320b2621bac7561a05e275514baa44785a` |
| `ffunicode.c` | `source/ffunicode.c` unmodified (only table 437 is compiled) | `3f1632c1f1e64b0b683b0d7e51341b9870728f398604869dd8211f1819509a8e` |
| `00history.txt` | `source/00history.txt` | `f3645300ebcebcd7a7e0c35035133db697e325d0ad163a549b5ec943f6688883` |
| `ffconf.h.orig` | `source/ffconf.h` (renamed so that `#include "ffconf.h"` picks `core/ffconf.h`) | `202a7321066873fb3fa8c6ca83eba2b5964a091c366962f87ebd86332652430a` |
| `LICENSE.txt` | the archive's `LICENSE.txt` | `2576183a3e1c2d2f4b3628a7ef93c2f937879698abdd6d554dd718e79062e079` |

- Not taken: `diskio.c`, `ffsystem.c` (ours is `core/caldisk.c`; an OS and `ff_memalloc` are not needed: FF_USE_LFN 1, FF_FS_REENTRANT 0),
  documentation.
- License: FatFs license (BSD-style, 1 clause) — `LICENSE.txt`: source with this notice may be redistributed with or
  without modifications; in binary form the notice is not required.
- Configuration — `core/ffconf.h` (differences from `ffconf.h.orig`: FF_CODE_PAGE 437, FF_USE_LFN 1 — reasons at the top of that file).
- Build: `mk.sh` compiles `ff/ff.c`, `ff/ffunicode.c` with the same flags as the core (-Wall -Wextra -Werror; no warnings).
