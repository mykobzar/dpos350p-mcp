# What your app starts with

This page describes what an app finds when the loader jumps to it: the memory map, the link script, the CPU state, and
the boot-info block the loader leaves in memory. It is for developers writing an app. For the full DRAM map of the
device (stock firmware, loader) see [../09-reference/disk-and-memory.md](../09-reference/disk-and-memory.md); this page
keeps only the app's view.

Paths are under `mcpscope/tools/c1/app/` unless they start with `mcpscope/loader/`.

## Memory map seen by an app

DRAM is 64 MB at `0x40000000`…`0x44000000`. After the jump all of it belongs to the app. The stock firmware is no longer
running, although its code still sits at `0x40000000`.

| Range | Use | Source |
|---|---|---|
| `0x40100000`…`0x41F00000` | pool 0 of the core (also the CSI capture buffer of the scope app) | `core/hw.h` |
| `0x41FB8FE8` | the framebuffer the display scans: 1022 × 600, RGB565, stride `0x7FC` (2044 bytes) | `core/fb.c`, `mcpscope/loader/src/fw2.h` |
| `0x42F00000`…`0x43800000` | pool 1 of the core's `mem_alloc` (stops below the boot-info area while it is in use) | `core/hw.h`, `core/bootinfo.c` |
| `0x43200000` | the loader's buffer for the FPGA design file during the start (max 1 MB); free after the jump | `mcpscope/loader/src/ldr_apps.h` |
| `0x43700000` | **boot-info block** `DBI1`, 512 bytes | `mcpscope/loader/src/ldr_apps.h` |
| `0x43701000`…`0x43800000` | calibration data copied by the loader (device calibration first, then design calibration) | `mcpscope/loader/src/ldr_apps.c` |
| **`0x43800000`…`0x43FF0000`** | **the app**: `.text`, `.data`, `.bss` with the stacks, then the heap | `core/app.ld` |
| `0x43FF0000` | crash record (survives a watchdog reset) | `core/hw.h` |
| `0x43FF0100` | breadcrumbs (progress codes written by `bc()`) | `core/hw.h` |

## Link script

`core/app.ld`, in short:

```text
MEMORY { app (rwx) : ORIGIN = 0x43800000, LENGTH = 0x007f0000 }
ENTRY(plugin_init)
.text  : .text.plugin_init first, then .text.vectors, .text*, .rodata*
.data  : after .text            (loaded part = .text + .data)
.bss   : NOLOAD; SVC/SYS stack 64 KB, IRQ stack 16 KB, abort/undef/FIQ stack 4 KB
__heap_start = ALIGN(__bss_end, 4096); __heap_end = 0x43ff0000
ASSERT(plugin_init == 0x43800000) ; ASSERT(__bss_end <= 0x43ff0000)
```

So the payload's first byte is `plugin_init` (`core/start.S`), and `entry` in the `APP.BIN` header is 0.

## CPU state at the jump

The loader cleans the D-cache, invalidates the I-cache and the branch predictor, and calls the entry
(`mcpscope/loader/src/ldr_apps_dev.c`). If the app ever returns, the loader reboots.

At that moment the CPU is in **SVC mode with IRQs enabled**. The MMU and caches are on, with the stock firmware's table
at `0x42e38000`.

`core/start.S` then:

1. masks IRQ and FIQ first, so stock interrupt sources never reach the stock vectors again;
2. sets one stack per mode inside its own BSS;
3. clears BSS;
4. installs its own vector base;
5. calls `core_start()` in `core/core.c`.

`core_start()` runs in this order:

1. watchdog 16 s;
2. silence the stock timer interrupt; `irq_init` (GIC-400);
3. its own flat MMU table;
4. timer;
5. `fpga_bus_acquire()`: the fixed first access to the FPGA bus (rule 5 in
   [device-rules.md](device-rules.md#the-fpga-bus-on-port-e));
6. read the previous crash record;
7. `bootinfo_init()`;
8. switch USB off if the loader left it on (`usb_quiesce()`; the USB D+ pull-up stops QC charging);
9. `fb_init()`;
10. **`app_main()`** — your code;
11. `sys_reset()` if `app_main()` ever returns.

## The boot-info block `DBI1` at `0x43700000`

512 bytes, little-endian.

- Magic `0x31494244` ("DBI1"), contract version 1.
- A CRC-32 covers bytes 16…511. The loader computes it last and writes the magic after it.
- The reference layout is `struct ldr_bootinfo` in `mcpscope/loader/src/ldr_apps.h`.

| Offset | Field | Meaning |
|---|---|---|
| 0 | `magic`, 4 `contract`, 8 `size`, 12 `crc` | header |
| 16 | `launcher[16]` | loader build string, `mcpscope-ldr41` for loader 2.4.0 and 2.4.1, `mcpscope-ldr60` for 2.6.0, `mcpscope-ldr70` for 3.0.0, `mcpscope-ldr71` for 3.1.0 |
| 32 | `reason` | 1 = started from the screen, 2 = from the PC |
| 36 | `tick_ms` | stock timer at the jump |
| 40 | `fw_check` | result of the loader's signature check of the stock firmware 2025-06-19 |
| 44 | `flags` | bits: `FPGA_LOADED`, `FPGA_SIG`, `CAL`, `USB_ON`, `USB_HOST`, `CHARGING`, `SID`, `L3` (bit 7: fields from 272 on are filled) |
| 48 | `app {addr,len}`, 56 `app_entry`, 60 `app_sum` | the image the loader loaded |
| 64 | `app_desc_off` | always `0xFFFFFFFF` |
| 68 | `app_path[48]` | `/apps/<NAME>/<firmware>` |
| 116 | `fpga_usercode` | build of the chosen design; 0 = no design loaded for this start |
| 120…136 | `fpga_jtag_usercode`, `fpga_jtag_status`, `fpga_image_len`, `fpga_image_crc`, `fpga_load_ms` | what the ESP module reported about the load |
| 140 | `fpga_id[8]`, 148 `fpga_sig[8]` | what the loader read at FPGA registers `0x0001` and `0x006C` |
| 156 | `cal {addr,len}`, 164 `cal_crc` | design calibration in memory |
| 168 | `sid[4]` | the CPU's unique ID (read from `0x01C23800`) |
| 184 | `fb_addr`, 188 `fb_w`/`fb_h`, 192 `fb_stride`, 196 `fb_format` | `0x41FB8FE8`, 1022 × 600, `0x7FC`, 1 = RGB565 |
| 200 | `esp_link` | ESP module link state |
| 204 | `n_used`, 208 `used[8]` | memory ranges still in use; `used[0]` = `0x43700000`…`0x43800000` |
| 272 | `app_dir[16]` | folder name |
| 288 | `design_kind[16]` | the `design.<KIND>` that was loaded; "" = none |
| 304 | `cal_dev {addr,len}`, 312 `cal_dev_crc` | device calibration in memory |
| 316 | `l3_flags` | bits: `CAL_DEV`, `CAL_DESIGN`, `NO_CAL`, `CAL_REQ` |
| 320 | `reserved` | zeros |

The core reads the block in `bootinfo_init()` (`core/bootinfo.c`). It checks magic, contract, size, `n_used`, CRC,
ranges and the calibration CRC, keeps a copy, and clears the magic, so that a later warm start cannot trust a stale
block. Then use:

- `bootinfo()`, `bootinfo_state()` and `bootinfo_cal(&len)` to read it;
- `bootinfo_reserved(addr, len)` before using memory, to avoid ranges still in use;
- `bootinfo_text()` for a status line.

**Note.** The core's header `core/bootinfo_abi.h` does not name the fields at 272…319: it declares that area as
`reserved`. The bytes are the same. To read `app_dir`, `design_kind`
or `cal_dev` in your app, take the offsets from `mcpscope/loader/src/ldr_apps.h`.

## What is not handed over

- **No file system.** The stock FatFs is gone with the stock firmware. An app that needs the disk brings its own driver
  (`core/sdmmc.c` with FatFs in `ff/`), and disk writes are restricted ([device-rules.md](device-rules.md#disk-writes)).
- **No loader services.** You cannot call back into the loader. To install files, update the loader or change apps,
  reboot into the loader.
- **No guaranteed FPGA design.** Check `fpga_usercode` and `flags`, and identify the design yourself before you write
  any FPGA register ([device-rules.md](device-rules.md#fpga-registers)).

Next: [core-library.md](core-library.md)
