# Use the bare-metal core

The core is the code every app links: start-up, screen, touch, battery, power, the PC links over USB and Wi-Fi, and FPGA
access. This page lists its API by area and shows the main-loop pattern an app follows. It is for developers.

Location: `mcpscope/tools/c1/app/core/` (124 files). Paths on this page are relative to it unless they start otherwise.

- It is not a small SDK: it is the full core of the scope app `C1TEST`. The build (`mk.sh`) compiles **every**
  `core/*.c` except the files listed in `mcpscope/tools/c1/app/SKIP`. The linker drops unused functions
  (`--gc-sections`).
- The public API is declared in `hw.h` plus a few driver headers (`fpga_bus.h`, `usb_musb.h`, `usb_link.h`, `spi_esp.h`,
  `bootinfo.h`).
- Rule of the core: **no calls into the stock firmware, ever**.

## Start-up and system

| File | What | Functions |
|---|---|---|
| `start.S` | entry `plugin_init`, per-mode stacks, BSS clear, own vectors | — |
| `core.c` | `core_start()` (order on [app-runtime.md](app-runtime.md#cpu-state-at-the-jump)); crash handler: record → screen → reset after 8 s | `crash_last()` |
| `mmu.c`, `cache.c` | own flat MMU table, cache maintenance | `dcache_clean`, `dcache_invalidate`, `dcache_clean_invalidate`, `icache_invalidate_all` |
| `irq.c` | GIC-400 | `irq_init`, `irq_register(id, fn)`, `irq_enable`, `irq_disable`, `irq_lock` / `irq_unlock` |
| `timer.c` | 24 MHz generic timer | `time_us`, `time_ms`, `time_ticks`, `delay_us` |
| `idle.c` | WFI until the next 1 ms tick | `core_idle()` (call only when nothing is pending) |
| `wdog.c` | watchdog, armed with 16 s by the core | `wdog_feed()` (**call it from your main loop**), `wdog_enable`, `wdog_disable`, `sys_reset()` |
| `mem.c`, `memmap.c` | bump allocator over the own heap, then pool 1 | `mem_alloc(size, align)` |
| `lib.c` | `mem*`, `str*`, `ksnprintf` | — |

`sys_reset()` turns the generator output off, cleans the caches and lets the watchdog reset the CPU in about 0.5 s. The
device then comes back through the stock firmware, stage 0 and the **loader menu**. This is how an app exits.

> **Warning.** `sys_reset()` returns to the loader **only if the stock FPGA design is loaded**. A CPU reset keeps the
> FPGA design; with a design of this project in the FPGA the stock firmware hangs after the reset (seen on the test
> unit). Do as `C1TEST`: read FPGA register `0x0001` first, allow the reboot only when the stock design is identified,
> and otherwise tell the user to power off with the button.

## Screen and touch

| File | What | Functions |
|---|---|---|
| `fb.c` | the 1022 × 600 RGB565 framebuffer at `0x41FB8FE8` (stride 2044 bytes); a text console of 63 × 18 cells (16 × 32 font) | `fb_info()`, `fb_fill(x,y,w,h,c)`, `fb_text(x,y,s,fg,bg)`, `con_line(row,s)`, `con_printf(row,fmt,…)`, `con_color(row,fg,bg)`, `RGB565(r,g,b)` |
| `touch.c` | GT911 touch controller over bit-banged I²C on `PG6` (SDA) / `PG7` (SCL), address `0x5D` | `touch_poll(&pt)` → `struct touch_pt {x, y, down, n}`; it reads the panel at most every 50 ms and returns 1 if it read it now; `touch_errors()` |

- The app writes pixels directly into the framebuffer and never touches display-controller registers. The stock firmware
  set the display up. `fb_set_scanout()` exists but is not used by default.
- Backlight control was not found in the sources ❓.
- The touch driver does not reset the controller; the stock firmware already set it up. Its only write to the controller
  is the status clear `0x814E = 0`. Why `PE22`/`PE24` are never touched:
  [device-rules.md](device-rules.md#why-pe22-and-pe24-matter-most).

## Battery and power

| File | What | Functions |
|---|---|---|
| `lradc.c`, `batt_calc.c` | battery voltage by LRADC0, averaged like the stock firmware | `batt_poll()` (call often), `batt_mv()`, `batt_level()` (0…10), `batt_pct()`, `batt_level_guard()`, `batt_guard()` |
| `power.c` | power off, USB off | `power_off()`, `usb_quiesce()` |

`power_off()` writes the FPGA power-off register `0x0003` (`power.c`, `fpga_bus.c`):

- to an identified design of the project's own family it writes `0xA5` with a two-byte address; if the device is still
  on after 0.3 s, it tries the stock form `0x03 = 0x01`;
- to any other design it writes the stock form first, then `0xA5`.

> **Warning.** Trigger `power_off()` only from the person at the device or from the empty-battery rule. Never from a PC
> command.

The empty-battery rule used by `C1TEST`: battery level 0 in every 1 s average for 60 s, and not in the first 2 min after
the start → message → `power_off()`. Copy it from `mcpscope/tools/c1/app/apps/c1test/main.c` (the `low_n` /
`LOW_HOLD_MS` block).

## Links to the PC

| File | What | Functions |
|---|---|---|
| `usb_musb.c` | bare-metal USB device controller (same IDs `8888:2222` as the loader) | `usb_init(flags)`, `usb_poll()`, `usb_ready()`, `usb_deinit()` |
| `usb_link.c` | the app protocol (frames from `proto.c`) over USB bulk endpoints | `usb_link_poll()`, `usb_link_reset()` |
| `spi_esp.c` | SPI0 master to the ESP module; keeps the NOR chip select high | `spi_esp_open`, `spi_esp_close`, `spi_esp_xfer`, `spi_esp_frame`, … |
| `esp_link.c` | the same protocol over the ESP module and Wi-Fi; also holds the command dispatcher `proto_cmd()` shared by both links | `esp_poll()`, `esp_busy()` |
| `proto.c` | framing, CRC, sequence numbers | — |

USB is **off by default**. The core switches it off at the start, because the D+ pull-up stops QC charging, and the
device has only one USB port. Turn it on only when needed: `C1TEST` has a screen button for it and the protocol command
`USB_MODE`.

**Adding your own PC commands.** There is no separate plug-in point. `proto_cmd()` in `esp_link.c` first calls
`c1_cmd()` (`c1_cmds.c`). `c1_cmd()` admits only the commands on its list and answers every other command with
`E_UNSUPPORTED`. Admitted commands that `c1_cmd()` does not handle itself fall through to the common parser in
`esp_link.c` and to `cmds_v2()`. In the `C1TEST` build `cmds_v2.c` is in `SKIP`, and `c1_stubs.c` supplies an empty
`cmds_v2()`. An app with its own commands edits or replaces `c1_cmds.c` in its copy of the core. The protocol:
[protocol.md](protocol.md).

## FPGA access

| File | What |
|---|---|
| `fpga_bus.c` | the 8-bit parallel bus on port E. The core calls `fpga_bus_acquire()` at start. `fpga_bus_ok()` says the bus is usable. `fpga_id_read(id)` returns `FID_NONE`, `FID_STOCK`, `FID_OTHER` or `FID_FAMILY`. `fpga_bus_admit` writes only to an identified design of the allowed family (`c1_family.h`) |
| `fpga_cmds.c` | service registers: identification, generator, power |
| `fpga_csi.c` | high-speed receive from the FPGA over CSI1 + DMA (the scope data path) |
| `ms5351.c`, `analog.c`, `chan.c`, `trig*.c` | clock chip, analog front end (relays, gains), trigger |

These files follow the register map of this project's FPGA designs ([fpga-fast.md](fpga-fast.md)). An app with its own
FPGA design (RADIO, for example) brings its own register code, but it must keep the same bus rules
([device-rules.md](device-rules.md#the-fpga-bus-on-port-e)).

## Calibration and disk

- `cal.c`, `cal_apply.c`, `rxcal*.c`, `lanecal*.c` hold calibration data passed in the boot-info block.
- `caldisk.c` and `sdmmc.c` are an own SD driver used with FatFs R0.16 (`mcpscope/tools/c1/app/ff/`, third-party,
  BSD-style licence in `ff/LICENSE.txt`). They are used **only** to write calibration files into the app's own `CAL/`
  ([device-rules.md](device-rules.md#disk-writes)).

## Scope-only parts

The rest (`stream*`, `series*`, `p1*`, `p2rec`, `p4acc`, `rice`, `decim`, `xform`, `fmeas`, `capmeas`, `flowctl`, the
acquisition and memory arbiter, `events`) is the data path of the scope app ([../05-scope/](../05-scope/README.md)).
Files not built for `C1TEST` are listed in `SKIP`.

## The main-loop pattern

From `apps/c1test/main.c` (`app_main`, shortened):

```c
void app_main(void)
{
    struct touch_pt t = { 0, 0, 0, 0 };
    con_printf(0, "%s %s", C1_APP_NAME, C1_APP_VERSION);
    for (;;) {
        wdog_feed();            /* or the 16 s watchdog resets the device */
        batt_poll();
        batt_guard();
        esp_poll();             /* Wi-Fi link (protocol over the ESP module) */
        if (usb_on) {           /* only if the app switched USB on */
            usb_poll();
            usb_link_poll();
        }
        if (touch_poll(&t)) { /* t.x, t.y, t.down */ }
        /* ... draw at most every 200 ms with con_printf / fb_fill / fb_text ... */
        if (!usb_on && !esp_busy())
            core_idle();
    }
}
```

Next: [app-build-and-check.md](app-build-and-check.md)
