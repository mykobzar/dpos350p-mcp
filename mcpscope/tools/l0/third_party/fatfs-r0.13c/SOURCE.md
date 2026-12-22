# FatFs R0.13c (ChaN) — third-party code, unmodified

- Source: http://elm-chan.org/fsw/ff/arc/ff13c.zip, downloaded 2026-11-21; archive sha256
  `39feb00dced8585d0ec8f1f6acf47a2ae3ea4123c077a4c0f310b303e89ec391`.
- Taken unmodified: `source/ff.c`, `ff.h`, `diskio.h`, `ffunicode.c`, `00history.txt`, `LICENSE.txt`.
  `ffconf.h` from the archive is kept as `ffconf.h.orig` (so that `#include "ffconf.h"` picks our configuration
  `mcpscope/tools/l0/fatfs_conf/ffconf.h`; differences: FF_USE_MKFS 1, FF_CODE_PAGE 437, FF_USE_LFN 1, FF_FS_EXFAT 1).
- License: FatFs license (BSD-style, 1 clause) — `LICENSE.txt`.
- Purpose: a model of the stock DPOS350P firmware's file system (by analysis it is the R0.13 family).
  Built only for the PC (`mcpscope/tools/l0/fsmodel.py`).
