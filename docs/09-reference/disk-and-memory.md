# What lives on the disk and in memory

For developers, and for anyone who restores files by hand: the internal disk layout, what the loader writes and when,
the DRAM map during a loader and app run, and where FPGA designs and the ESP module firmware are stored. The stock files
are left alone; each app keeps everything it needs in its own folder.

## Internal disk

Managed NAND, 128 MB, FAT16 (shown as "120 MB"), long file names supported.

```text
/DPOSMCP.BIN            the loader (the only program file of this stack outside the app folders)
/DPOSMCP.BIN.new        temporary, only during a loader update
/apps/<NAME>/           one folder per app (format: 08-develop/app-folder.md)
/BACKUP/                flash and calibration backups made by the app Service
/Screenshots /Waveform /Captures     stock firmware files; left alone
*.iso                   starts the stock updater at the next power-on; no tool of this stack creates such a name
```

| Path | Used by |
|---|---|
| `/DPOSMCP.BIN` | the loader |
| `/apps/<NAME>/…` | apps, their FPGA designs and calibration |
| `/BACKUP/…` | the app Service: `FLASHnnn.BIN`, `FLASHnnn.TXT`, `CALnnn.BIN` |
| `/Screenshots`, `/Waveform`, `/Captures`, … | the stock firmware |
| `*.iso` in the root | the stock updater at the next power-on; do not leave one there by accident |

App folder format: [08-develop/app-folder.md](../08-develop/app-folder.md).

## What the loader writes

Only on a request from the PC (USB or Wi-Fi), and only while it shows its menu:

| Path | Operation | Condition |
|---|---|---|
| `/apps/<NAME>/…` | write, delete | install order: `APP.INF` is written last |
| the whole `/apps/<NAME>/` folder, or any file in its `CAL/` | delete | **question on the screen**, hold 2 s |
| `/DPOSMCP.BIN.new` | write, delete | only as part of a loader update |
| `/DPOSMCP.BIN` | replace | only by `LOADER_UPDATE` with a **question on the screen** |
| `/doom`, `/decoders` | delete only | folders left by the legacy line ([10-legacy](../10-legacy/README.md)) |
| anything else | refused | |

When it starts an app, the loader writes nothing to the disk. Apps do not write to the disk either, except
within narrow rules ([08-develop/device-rules.md](../08-develop/device-rules.md)). The released apps write in two cases:
the scope app's calibration write, and the new files of Service in `/BACKUP/`, made only by a key on the screen.

## DRAM (64 MB at `0x40000000`)

| Address | What |
|---|---|
| `0x40000000`… | stock firmware image (loaded by BT0) |
| `0x430F0000` | stage 0's file object (FIL) |
| `0x43100000` | the loader file `/DPOSMCP.BIN`. Stage 0 accepts up to 8 MB; the loader's link script (`mcpscope/loader/src/loader.ld`) uses `0x43100000`–`0x431FFFFF` for code, data and BSS. The 3.0.0 file is 142 848 bytes |
| `0x43200000` | buffer for an FPGA design file during an app start (up to 1 MB) |
| `0x43700000` | boot-info block `DBI1` for the app (512 bytes); calibration data from `0x43701000` |
| `0x43800000`–`0x43FF0000` | the app (code, data, BSS, stacks, heap) |
| `0x43FF0000` | crash record of the app core (survives a watchdog reset) |

Sources: `mcpscope/loader/src/ldr_apps.h`, `mcpscope/loader/src/ldr.h`, `mcpscope/tools/c1/app/core/hw.h`. The map as
an app sees it, with the frame buffer and memory pools: [08-develop/app-runtime.md](../08-develop/app-runtime.md).

## Where FPGA designs live

| Place | Content | Lifetime |
|---|---|---|
| FPGA configuration flash (inside the GW1N) | stock design | permanent; **never written by this stack** |
| FPGA SRAM | stock design after power-on, or an app's design loaded by the ESP module | until power-off |
| `/apps/<NAME>/FPGA/*.FPG` on the internal disk | the app's designs | until you delete them |

## Where the ESP module firmware lives

In the module's own flash: two app slots and the module's own boot loader. The tools update only the app slot; the
module's boot loader and partition table are never updated over Wi-Fi or through the loader. Flash layout:
[04-esp32/5-firmware.md](../04-esp32/5-firmware.md).
