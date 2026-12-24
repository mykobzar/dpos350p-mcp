# Start from a minimal app

This page gives the smallest app skeleton for adding your own function: text on the screen, a touch counter, the
battery, and a way back to the loader. It is for developers who have read [core-library.md](core-library.md).

> **Status: builds and packs on the PC; never run on the device, not pin-checked.** The repository has no "hello world"
> app folder; this page is the skeleton. With the core of this repository, today's `SKIP` list and Arm GNU Toolchain
> 14.2.Rel1, `mk.sh hello` links it (about 81.5 KB of `.text`, 240 KB of `.bss` including the stacks) and `mkplugin.py
> check` accepts the packed `APP.BIN`. The smallest real app is `mcpscope/tools/c1/app/apps/c1test/main.c` (338 lines).
> Pass the pin check ([app-build-and-check.md](app-build-and-check.md#the-pin-check)) before this app goes near the
> device.

## Files

```text
mcpscope/tools/c1/app/apps/hello/main.c      # your app (mk.sh picks up apps/<APP>/*.c and *.S)
```

## `main.c`

```c
/* hello: text on the screen, a touch counter, battery, "tap the top-right corner = back to the loader".
 * No FPGA register writes, no USB, no disk. */
#include "hw.h"
#include "fpga_bus.h"      /* fpga_bus_ok(), fpga_id_read(), FID_*, FPGA_ID_LEN */

void app_main(void)
{
    struct touch_pt t = { 0, 0, 0, 0 };
    u32 taps = 0, t_draw = 0;
    int prev_down = 0;

    con_line(0, "hello - minimal mcpscope app");
    con_line(1, "tap anywhere: counter; tap top-right corner: back to the loader");

    for (;;) {
        u32 now = time_ms();

        wdog_feed();                       /* the core armed a 16 s watchdog */
        batt_poll();

        if (touch_poll(&t)) {
            if (t.down && !prev_down) {
                taps++;
                if (t.x > 900 && t.y < 80) {
                    u8 id[FPGA_ID_LEN];
                    /* reboot to the loader only with the stock design in the FPGA */
                    if (fpga_bus_ok() && fpga_id_read(id) == FID_STOCK)
                        sys_reset();
                    con_line(5, "own FPGA design loaded: power off with the button");
                }
            }
            prev_down = t.down;
        }

        if (now - t_draw >= 200) {
            t_draw = now;
            con_printf(3, "taps %u   battery %u%%  %u mV", taps, batt_pct(), batt_mv());
        }
        core_idle();                       /* WFI until the next 1 ms tick */
    }
}
```

What it relies on:

- `core_start()` has already set up the watchdog, MMU, timer, FPGA bus, boot info, the framebuffer, and switched USB off
  ([app-runtime.md](app-runtime.md#cpu-state-at-the-jump));
- `con_*`, `touch_poll`, `batt_*`, `wdog_feed`, `sys_reset`, `core_idle` and `time_ms` come from `core/hw.h`;
- `fpga_bus_ok`, `fpga_id_read`, `FID_STOCK` and `FPGA_ID_LEN` come from `core/fpga_bus.h`.

What it leaves out on purpose:

- no PC link: no `usb_init`, no `esp_poll`;
- no FPGA writes;
- no empty-battery power-off. Copy that block from `apps/c1test/main.c` (`low_n` / `LOW_HOLD_MS`) if the app is meant to
  run for a long time ([core-library.md](core-library.md#battery-and-power)).

## Build and pack

1. Build:
   ```sh
   cd mcpscope/tools/c1/app
   SKIP="$(grep -v '^#' SKIP | tr '\n' ' ')" sh mk.sh hello
   cd ../../../..
   ```
   Expected: `build/hello/app.bin`, `app.syms`, `app.lst`, `app.elf` under `mcpscope/tools/c1/app/`, and `plugin_init`
   at `43800000` in the printed symbols. If it fails after you change the core or `SKIP`: a missing symbol usually means
   a file in `SKIP` that the core still references (`core/c1_stubs.c` shows how `C1TEST` fills such gaps).
2. Pack and check `APP.BIN`:
   ```sh
   mkdir -p /abs/out/HELLO
   python3 tools/mkplugin.py app mcpscope/tools/c1/app/build/hello/app.bin mcpscope/tools/c1/app/build/hello/app.syms \
       /abs/out/HELLO/APP.BIN --name "hello" --flags 1
   python3 tools/mkplugin.py check /abs/out/HELLO/APP.BIN
   ```
   Expected: a line starting with `OK:`.
3. Write `APP.INF` with `mcpscope.tools.l3.appinf.build`, which computes the sum
   ([app-build-and-check.md](app-build-and-check.md#pack-your-own-app-by-hand)). The result looks like:
   ```text
   format=1
   name=hello
   text=Minimal example: text, touch, battery
   version=0.0.1
   firmware=APP.BIN
   cal=optional
   tmp=0
   sum.APP.BIN=<length>,<CRC-32>
   ```
   There are no `design.*` lines, so the loader loads no FPGA design. The app runs with whatever design is in the FPGA,
   which after power-on is the stock one.

## What is still missing before the device

1. **The pin check.** `gate_c1.py` rebuilds through `build.py`, which is fixed to `c1test`. For a new app you need
   copies of `build.py` and `gate_c1.py` with your app's name (they are not in the repository), and a manual file for your listing.
2. **Install** the folder through the loader: `python3 -m mcpscope.tools.wifi install --name HELLO --src /abs/out/HELLO
   …` ([../03-loader/apps.md](../03-loader/apps.md)). Battery at least 40 %.
3. Start it from the menu with one touch. Without [menu fields](app-folder.md#menu-fields) its tile shows a "no icon"
   picture.

Next: [fpga-fast.md](fpga-fast.md)
