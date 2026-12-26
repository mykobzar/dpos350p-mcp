# List of places in the ESP module firmware code that change the lines to the device (the "pins" gate)

Task M0-A (mcpscope, cycle M0), 2026-11-26; **revision M0-S (merge of M0-A + M0-B + M0-V, version 0.14.0)** — §3c, §3d,
ELF check, new places (the RESET interrupt disables the JTAG outputs, update of M0-B); **revision M0.1 (version 0.14.1, 2026-11-27)** — MISO window:
`sl_window_close`/`sl_window_open` without an output by GPIO register level (#71), the window timer is stopped first (#79), the RESET interrupt
releases MISO (#80); §1, §2 (ROM `gpio_matrix_out` from the disassembly), §3, §3b, §3c, §4; **revision M0.1-B (version 0.14.2, 2026-11-27)** — review of M0.1 R-1:
the RESET interrupt counts edges and with the window open releases MISO on any edge, the window open compares the counter with the snapshot taken when the slave buffer was armed (`post_setup_cb` → `sl_post_setup`, finding #84); R-3 — the number in §4; §1, §2, §3, §3c, §4; **revision M0.2 (version 0.14.3, 2026-11-27)** — frame 10 op 5 "module restart" (#85, S3 §9.2):
new places `upd_restart_req` → task `upd_restart_task` → `restart_later` (§3, §3b; `upd_restart_task` added to the gate's `WRAPPERS`); MISO reply window
deadline 1 000 ms from the end of the frame transfer (#89, #106): driver callback `post_trans_cb` → `sl_post_trans` (§2), condition in
`sl_window_open` (§1, §3, §4) — no new writes to pin registers; **revision M1-A (2026-11-27, firmware version number unchanged — merge M1-S)** —
hold key per S3 2.14 §5.3, §5.4 (Ch-007, #114): new places `btn_press_hold`, `btn_timer_cb`, `btn_off_cb`, `btn_cmd_release`,
`key_rule_check`, `key_id_ok` (all six — in the gate's `WRAPPERS`), `h_button_release`, parsing of frame 10 op 6 in `upd_sl_frame`; removed:
key release by the load watcher `fs_watch_cb` and the `key_ms` timer; §3, §3b, §4 (Lin-3, Lin-4). No new external symbols
(the same key GPIO3 through the same `gpio_set_level`/`gpio_set_direction`/`gpio_hold_dis`/`rtc_gpio_hold_dis`; JTAG — the existing
`jtag_read_op` with whitelisted instructions 0x11, 0x01). **revision M1-B (network C1–C8, S3 2.14 §2; version unchanged — merge M1-S)** —
removed the module restart for lack of a network (`monitor_task` → `esp_restart`, §3, §3b); network decisions — `net_logic.c` (pure functions, no pins), execution
`net_step`/`ap_set`/`sta_apply`/`wifi_start` — only Wi-Fi and NVS functions; §3c (casts in `ap_cfg_check`, `net_status_json` instead of `h_status`),
§3d (`strnlen` added; `cJSON_IsNumber`, `nvs_set_u8` no longer used); no new writes to pin registers and no new paths to them. **revision M1-S (merge of M1-A + M1-B, version 0.15.0, 2026-11-27)** — the `monitor_task` rows merged (no restart for lack of a network, rollback waits for the key); numbers in §4 — from build 0.15.0; **return 1 of M1-S (pin review of 0.15.0)** — S-1 `h_fl_status` reads JTAG under the flag, S-2 a load (HTTP and C4) does not start with the key pressed "for N ms" (`key_ms_pressed`), M-3 `key_rule_check` — snapshot of the RESET edge counter and of JTAG operations not issued, M-2 `?ms=0` with the flag busy — 409, M-1 the key descriptions in §1, §3, §4 rewritten from the code. **revision T8 (version 0.16.0, 2026-12-25; `the T8 specification` §6, tasks A2, A3)** — firmware without compiled-in passwords: start-up states `NEVER SET UP` / `SET UP` / `LOCKED`, three route tables, first-setup page, passwords in NVS, new object `auth_logic.c.obj` (pure logic, no pin name in it). **One** new place: `h_setup_post` starts `restart_later` as a task after the first setup (§3, §3b) — the same path as `h_reboot`. No new call that changes pins, no row removed. §3c: +5 allowed places, each named in its row (`cfg_frame11` 3 → 4, `(outside a function)` `asm` 2 → 4, `auth_load` 1 new, `h_setup_get` 1 new, `web_start` 1 removed, `wifi_start` 3 → 4). §3d: +2 symbols of the embedded `setup.html`; no new IDF, ROM or driver function (the settings lock uses the mutex functions already in the list; `WIFI_AUTH_WPA2_WPA3_PSK` and `WPA3_SAE_PWE_BOTH` are constants). §3e, ELF check — unchanged. The exclusion of a file named `secrets.h` is removed from `check_lines.py`, `test/lines/run.sh` and `test/mutations.py`: the file no longer exists and no file of `main/` is hidden from the gate. Numbers and the T8 item — §4. **revision "first setup in one pass" (version 0.16.0, 2026-12-25; change note Ч-049 §7, S3 2.20 §9.5.2)** — the user chooses the protection (project decision 2026-12-25): passwords may be absent by a stored choice, the home network is part of the first setup, the setup page lists the networks in reach, a foreign `Origin`/`Host` is refused, a client on the access point keeps a module awake during the first setup. New files `main/setup_logic.c`, `setup_logic.h` — pure logic without a pin name, compiled as part of `main.c` (`#include`, like `net_logic.c`): the number of objects stays 4. **No new place** in §3 and §3b: no new call that changes pins, no new task, no new restart; the one path from a request without a login to a place of this list is still `h_setup_post` → `restart_later`. The sleep condition is still only in `monitor_task` (unchanged, byte for byte); the new code only moves the moment `s_stay_until_us` (in `net_step` and `app_main`), as `/api/stay` does, with an upper limit. §3c: counts per function unchanged (the new code has no pointer cast: names of networks go through `const void *`). §3d: **+2 symbols**, both Wi-Fi driver functions without a pin — `esp_wifi_scan_stop`, `esp_wifi_clear_ap_list` (`esp_wifi_scan_start`, `esp_wifi_scan_get_ap_records` were in the list). §3e, ELF check — unchanged. With "no login" chosen, the handlers that drive lines are reached without a password — by a project decision; the route tables by state and the `Origin`/`Host` refusal stand before them (§4). Basis: S0 §3.2, §5.3; S3 §5.6 (Lin-1…Lin-7, item 2 "a list of all places…
including library calls"), project rules 7a.9, section 0. Marks: ✅ checked against the source/by a test · 🟡 probable · ❓ not established.

**Library: ESP-IDF 5.5.6** (`~/esp/esp-idf-v5.5`, `git describe` = v5.5.6), component mdns 1.15.1 (does not touch the lines).
When the IDF version changes the list is compiled again: `check_lines.py` refuses if the version differs.

Check: `python3 mcpscope/esp/check/check_lines.py` (after `./build.sh c5`) — five comparisons: object (§3b), source (§3),
forbidden patterns in the source (§3c), the frozen list of external symbols (§3d), ELF (early hook `mspi_init` →
`__wrap_esp_mspi_pin_init`, the first startup function — `ln_early_init`; M0-S after the repeated review of M0-A, S-1 and M-4). The first two (review of M0, S-2): **object
code** of the main component (§3b, the main one) and the source (§3). Source: in `mcpscope/esp/main/*.c, *.h` all mentions (not only
calls: pointers, `#define` bodies, initialisers), GPIO/IO_MUX/LP register macros (except reads `REG_READ`), numeric addresses
0x6009xxxx/0x600Bxxxx, field writes through a pointer to registers; then — calls that change pins
(functions `gpio_*`, `rtc_gpio_*`, `rtcio_*`, `esp_rom_gpio_*`, `gpio_ll_*` except reads, register writes `REG_WRITE` and
`GPIO.`/`IO_MUX.`, drivers with pins `spi_slave_*`, `spi_bus_*`, `ledc_*`, `uart_set_pin`, `i2c_*`…, sleep
`esp_sleep_*`/`esp_deep_sleep_*`, restart `esp_restart`, rollback, shutdown handler, crash `__real_*`), and also calls of
own functions that drive lines (`btn_press`, `jtag_lines_take`, `sl_window_open`… — the `WRAPPERS` list in the script),
registering them as a timer handler and starting them as a task. Compared with the table below by (file, function, call, count). A new
call that is not in the table, a vanished one, or a different count — refusal (code 1). Line numbers in the table are for reference and are not compared.

Note: the key strings in the third column of the §3 table and in the second column of the §3b and §3c tables (suffixes such as
"(task)", "(timer handler)", "(outside a function)") are produced verbatim by `check_lines.py` and compared as text.

## 1. Module lines to the device (S0 §3.2, `main/pins.h`, XIAO ESP32-C5 board)

| line | GPIO | rule | what drives it in the firmware |
|---|---|---|---|
| RESET (processor reset) | 0 | only open drain to 0; second role — "device on" indicator | `h_reset` (100 ms) |
| CS | 12 | input only, no pulls (Lin-6) | nothing ✅ |
| CLK | 8 | input only, no pulls | nothing ✅ |
| MOSI | 10 | input only, no pulls | nothing ✅ |
| MISO | 9 | output only in the reply window ≤ 20 ms, only with RESET = 1; only by the SPI2 signal, never by GPIO register level (M0.1, #71) | `sl_window_open/close`; released at RESET = 0 — `ln_reset_isr` (M0.1, #80), since 0.14.2 — on any RESET edge with the window open; a RESET edge after the slave buffer is armed (before a frame is received) cancels the window (M0.1-B, R-1, #84); without the GPIO interrupt service the window does not open (M0.1-B, review B2-2); since 0.14.3 — does not open for a frame whose transfer ended > 1 000 ms ago (M0.2, #89, #106: the loader considers the line free 3 025 ms after its last transfer) |
| TCK | 5 | output only during a JTAG operation with RESET = 1; pull-down allowed | `jtag_lines_take/free`, `jtag_tick/clock`, `fl_shift`; disabled by `ln_reset_isr` (M0-S) |
| TMS | 4 | same; pull-up only with RESET = 1 (Lin-7) | same; pull-up — `ln_tms_pull_rule` |
| TDI | 25 | same, no pulls | same |
| TDO | 1 | input only, no pulls (Lin-6) | nothing ✅ |
| button key | 3 | output 1 only on command: press for N ms — with a limit (≤ 600 000 ms, timer); hold (configuration load, `hold=1`) — no deadline, released by rule 5.3, the "release the key" command, RESET = 0 > 5 s (S3 2.16 §5.3, §5.4, Lin-4; M1-A); pull-down allowed | `btn_press`/`btn_press_hold`/`btn_release` |
| SDA, SCL | 23, 24 | input only, do not touch | nothing ✅ |
| fan | 7 | own circuit (not a line to the device's chips) | `fan_set` (ledc) |

## 2. What library calls do to the pins (IDF 5.5.6, from the source)

| call | what it changes | source |
|---|---|---|
| `gpio_config` | for every pin of the mask: `rtc_gpio_deinit` (LP pins 0…6), input, open drain, output (`gpio_output_enable/disable`), pulls exactly as in the structure, interrupt type, IO_MUX function = GPIO | `esp_driver_gpio/src/gpio.c:347-443` ✅ |
| `gpio_set_direction` | input on/off, output on/off (`gpio_output_disable`: clear the enable, OE from the register, GPIO function; `gpio_output_enable`: GPIO signal, enable, GPIO function), open drain; does **not** change pulls | `gpio.c:213-227, 315-345` ✅ |
| `gpio_set_level` | output register (reaches the pin only if the output is enabled) | `gpio.c:245` ✅ |
| `gpio_set_pull_mode` | pull-ups/pull-downs | `gpio.c:279-313` ✅ |
| `gpio_reset_pin` | **pull-up** (for pins able to be outputs), pull-down off, input and output off, `rtc_gpio_deinit`, GPIO function, interrupt off | `gpio.c:462-480` ✅ — this is why pins are not given to drivers, and `jtag_lines_take` sets `GPIO_FLOATING` right after it |
| `gpio_hold_dis` / `rtc_gpio_hold_dis` | for LP pins 0…6 — bit `LP_AON.gpio_hold0`; the pin takes the register values | `gpio.c:764-781`, `rtc_io.c:250-257` ✅ |
| `rtc_gpio_force_hold_dis_all` | only the global hold (PMU `pad_hold_all`); not the `gpio_hold0` bits | `rtc_io.c:268-275`, `hal/esp32c5/include/hal/rtc_io_ll.h:307-310` ✅ |
| `rtc_gpio_deinit` | pin function — digital (`LP_AON.gpio_mux_sel`); does not touch LP registers if LP IO is not in use | `rtc_io.c:66-86`, `rtc_io_ll.h:83-96` ✅ |
| `rtc_gpio_isolate` | **on C5 — only LP registers** (`LP_IO_MUX` pulls and input, `LP_GPIO` output), then hold. The digital IO_MUX pull-up is **not removed**, and with the pin in digital mode the hold fixes its pull-up | `rtc_io.c:279-289`, `hal/rtc_io_hal.c:80-86`, `rtc_io_ll.h:113-116, 148-151, 213-217, 273-276` ✅ — in 0.13.11 the TMS pull-up went into sleep |
| `gpio_ll_output_disable` / `gpio_ll_matrix_out_default` / `gpio_ll_set_level` / `gpio_ll_pulldown_en` / `gpio_ll_pullup_en` / `gpio_ll_pullup_dis` | one register each (`enable_w1tc`; `func_out_sel_cfg` = GPIO signal, OE from the peripheral; `out_w1ts/w1tc`; `IO_MUX.fun_wpd`/`fun_wpu`) | `hal/esp32c5/include/hal/gpio_ll.h:71-119, 291-294, 337-360` ✅ |
| `esp_rom_gpio_connect_out_signal` (ROM `gpio_matrix_out`) | **two writes in order**: (1) `GPIO_FUNCn_OUT_SEL_CFG` as one word = signal \| `out_inv`<<9 \| `oen_inv`<<11 (bit 10 `oen_sel` = 0 — output enable from the peripheral); (2) `GPIO_ENABLE_W1TS` (pin bit, for pins < 32). So: selecting the GPIO signal (`SIG_GPIO_OUT_IDX`) with the enable bit set — output by GPIO register level (this is how 0.14.0 closed the window, #71); selecting a peripheral signal from the "input" state — from the very first write the peripheral drives the pin, the GPIO register level is not output | `esp32c5.rom.api.ld:21` (`esp_rom_gpio_connect_out_signal = gpio_matrix_out`), `esp32c5.rom.ld:259` (0x40000714) → disassembly of the C5 ROM from `~/.espressif/tools/esp-rom-elfs/20260528/`: `esp32c5_rev100_rom.elf` `gpio_matrix_out` 0x4002663e–0x4002667e (sha256 `49693d74…e27a`), `esp32c5_rev0_rom.elf` 0x40024ca4–0x40024ce4 (sha256 `34141e69…30ad`) — same code ✅; there is no patch for C5 (`esp_rom/patches/esp_rom_gpio.c` — ESP32/S2 only) ✅ |
| `esp_rom_gpio_connect_in_signal` (ROM `gpio_matrix_in`) | only a peripheral signal input from a pin or a constant; does not change the pin | `esp32c5.rom.api.ld:20` 🟡 |
| `gpio_set_intr_type`, `gpio_install_isr_service`, `gpio_isr_handler_add` | interrupt type and enable of the pin, handler; do not change the electrical state of the pin | `gpio.c:159-173, 532-572` ✅ |
| `spi_slave_initialize` / `spi_slave_free` / `spi_slave_queue_reset` with pins −1 and `SPICOMMON_BUSFLAG_GPIO_PINS` | do not touch pins: `spicommon_bus_initialize_io` — only pins ≥ 0, `spicommon_bus_free_io_cfg` → `gpio_reset_pin` only for valid pins. M0.1-B: callback `post_setup_cb` = `sl_post_setup` (IRAM, no calls, only stores the RESET edge counter snapshot in `s_sl_t_rst[]`) — called in `spi_intr` after the transfer is armed (`spi_slave.c:758-793`), does not touch pins. M0.2: `post_trans_cb` = `sl_post_trans` (IRAM 0x4080348e in the 0.14.3 ELF; only `esp_timer_get_time` — IRAM 0x40803282, `.iram0.text`, and stores the time in `s_sl_t_end[]`, DRAM) — called in `spi_intr` at the end of a transfer before the result is delivered (`spi_slave.c:728-734`), does not touch pins | `esp_driver_spi/src/gpspi/spi_common.c:651-716, 745-757` (references of 0.13.11, `spilink.c:613-618`) ✅ |
| `spi_slave_queue_trans`, `spi_slave_get_trans_result` | driver queue, no pins | ✅ |
| `ledc_channel_config` / `ledc_stop` / `ledc_timer_config` | only `PIN_FAN` (7) | ✅ |
| `esp_sleep_enable_ext1_wakeup_io` + `esp_deep_sleep_start` | when going to sleep: RESET (0) — LP function, LP input, LP pulls unchanged; `esp_sleep_isolate_digital_gpio` is not called on C5 (`SOC_GPIO_SUPPORT_HOLD_SINGLE_IO_IN_DSLP = 1`) | `esp_hw_support/sleep_modes.c:885-897, 2091-2135`; `soc_caps.h:241` ✅; LP pulls on RESET after power-up — ❓ (the LP_IO_MUX reset state was not checked) |
| `esp_restart` | shutdown handlers (`pins_release_shutdown`), then a processor reset; GPIO — as they were before `pins_safe` | comment in `main.c` "crashes" 🟡 (from 0.13.11; the test model takes this worst case) |
| `esp_ota_mark_app_invalid_rollback_and_reboot` | rollback and `esp_restart` | ✅ |
| `__real_xt_unhandled_exception`, `__real_panicHandler`, `__real_esp_panic_handler` | IDF crash path after the wrapper releases the lines | `main.c` "crashes", `main/CMakeLists.txt` (-Wl,--wrap) ✅ |

**Outside the firmware's calls (before `app_main`)**, IDF 5.5.6 at startup:
- `esp_sleep_startup_init` (`CONFIG_ESP_SLEEP_GPIO_RESET_WORKAROUND=y`, `sleep_gpio.c:227-235`): for all pins — the **sleep mode**
  settings (input/output/pulls off) and automatic switching to sleep; does not change the active pin state;
  the firmware does not use light sleep ✅. Console — USB-Serial-JTAG (GPIO 13/14), not UART: pins CS/12 are not touched ✅
  (`sdkconfig.c5`: `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`).
- `esp_deep_sleep_wakeup_io_reset` after sleep (`cpu_start.c:825-829`, `sleep_gpio.c:190-220`): clears the hold of the
  wake-up pin (RESET) ✅.
- **Pin state after a reset of the digital part** (power-up, exit from deep sleep, RTC watchdog, brownout,
  EN) — ESP32-C5 datasheet v1.5, table 2-1 "After Reset" (`esp32-c5_datasheet_en.pdf`,
  pp. 19-20) ✅: GPIO0 (RESET), GPIO1 (TDO) — nothing; GPIO3 (key), 5 (TCK), 8 (CLK), 9 (MISO), 10 (MOSI), 23, 24 (SDA, SCL),
  25 (TDI) — IE; **GPIO4 (MTCK, TMS) — IE, WPU; GPIO12 (U0RXD, CS) — IE, WPU**; no outputs on the lines. The pull-ups on TMS and CS
  stay until the first firmware code: `__wrap_esp_mspi_pin_init` (lines.c, the first `mspi_init()` call in `call_start_cpu0`,
  `cpu_start.c:598, 977`) and the fallback `ESP_SYSTEM_INIT_FN(ln_early_init, CORE, BIT(0), 0)`. The rest — ROM and the second-stage bootloader
  (not changed by a Wi-Fi update, not relied upon) — a named residual risk (M0-A "Return 1", B-1).
- After `esp_restart`/a crash (processor-only reset, `esp_restart_noos` → `esp_rom_software_reset_cpu`,
  `esp_system/port/soc/esp32c5/system_internal.c:115-125`) the GPIO/IO_MUX registers are not reset ✅; whether the ROM touches
  U0RXD (CS) on such a restart — ❓.

## 3. Code places — source (table for `check_lines.py`)

Columns: file; function (or `#define NAME`, `ESP_SYSTEM_INIT_FN`); what (call, name without a call — pointer/initialiser,
timer handler, task, register address, field write); count in the function; on which command; what limits it. No line
numbers: the key is the function name (review of M0, minor).

<!-- lines:begin -->
| file | function | what | count | on command | limited by |
|---|---|---|---|---|---|
| `fpgaload.c` | `fl_cfg_off` | `fl_ir` | 2 | configuration load step | fl_poll 100 |
| `fpgaload.c` | `fl_cfg_off` | `fl_poll` | 1 | configuration load step | fl_poll 100 |
| `fpgaload.c` | `fl_cfg_on` | `fl_ir` | 1 | configuration load step | fl_poll 100 |
| `fpgaload.c` | `fl_cfg_on` | `fl_poll` | 1 | configuration load step | fl_poll 100 |
| `fpgaload.c` | `fl_dr32` | `jtag_tick` | 6 | configuration load step | 32 bits |
| `fpgaload.c` | `fl_ir` | `jtag_tick` | 8 | configuration load step | whitelist fl_op_ok; 16 clocks |
| `fpgaload.c` | `fl_load` | `fl_cfg_off` | 5 | /api/fpga/load (after arm, crc), C4 LOAD | FL_OFF_GOTO before each step; arm window 5 min; once |
| `fpgaload.c` | `fl_load` | `fl_cfg_on` | 2 | /api/fpga/load (after arm, crc), C4 LOAD | FL_OFF_GOTO before each step; arm window 5 min; once |
| `fpgaload.c` | `fl_load` | `fl_dr32` | 1 | /api/fpga/load (after arm, crc), C4 LOAD | FL_OFF_GOTO before each step; arm window 5 min; once |
| `fpgaload.c` | `fl_load` | `fl_ir` | 8 | /api/fpga/load (after arm, crc), C4 LOAD | FL_OFF_GOTO before each step; arm window 5 min; once |
| `fpgaload.c` | `fl_load` | `fl_poll` | 1 | /api/fpga/load (after arm, crc), C4 LOAD | FL_OFF_GOTO before each step; arm window 5 min; once |
| `fpgaload.c` | `fl_load` | `fl_read32` | 4 | /api/fpga/load (after arm, crc), C4 LOAD | FL_OFF_GOTO before each step; arm window 5 min; once |
| `fpgaload.c` | `fl_load` | `fl_shift` | 1 | /api/fpga/load (after arm, crc), C4 LOAD | FL_OFF_GOTO before each step; arm window 5 min; once |
| `fpgaload.c` | `fl_load` | `jtag_lines_free` | 1 | /api/fpga/load (after arm, crc), C4 LOAD | FL_OFF_GOTO before each step; arm window 5 min; once |
| `fpgaload.c` | `fl_load` | `jtag_lines_take` | 1 | /api/fpga/load (after arm, crc), C4 LOAD | FL_OFF_GOTO before each step; arm window 5 min; once |
| `fpgaload.c` | `fl_load` | `jtag_tick` | 3 | /api/fpga/load (after arm, crc), C4 LOAD | FL_OFF_GOTO before each step; arm window 5 min; once |
| `fpgaload.c` | `fl_poll` | `fl_status` | 1 | configuration load step | ≤ ms polls, abort fl_off() |
| `fpgaload.c` | `fl_read32` | `jtag_read_op` | 1 | read of IDCODE/status/USERCODE | RESET = 0 — not driven |
| `fpgaload.c` | `fl_restore_stock` | `fl_ir` | 2 | interrupted load (after erase) | only after RESET = 1 for 5 ms in a row; budget 50 ms; 0x3C, 0x02 |
| `fpgaload.c` | `fl_restore_stock` | `fl_read32` | 2 | interrupted load (after erase) | only after RESET = 1 for 5 ms in a row; budget 50 ms; 0x3C, 0x02 |
| `fpgaload.c` | `fl_restore_stock` | `jtag_lines_free` | 1 | interrupted load (after erase) | only after RESET = 1 for 5 ms in a row; budget 50 ms; 0x3C, 0x02 |
| `fpgaload.c` | `fl_restore_stock` | `jtag_lines_take` | 1 | interrupted load (after erase) | only after RESET = 1 for 5 ms in a row; budget 50 ms; 0x3C, 0x02 |
| `fpgaload.c` | `fl_restore_stock` | `jtag_tick` | 2 | interrupted load (after erase) | only after RESET = 1 for 5 ms in a row; budget 50 ms; 0x3C, 0x02 |
| `fpgaload.c` | `fl_shift` | `GPIO_OUT_W1TC_REG (register address)` | 2 | configuration data write | ≤ FL_MAX (1 MB); every 64 bytes fl_off() — RESET = 0 or the watcher — abort without a single clock |
| `fpgaload.c` | `fl_shift` | `GPIO_OUT_W1TS_REG (register address)` | 3 | configuration data write | ≤ FL_MAX (1 MB); every 64 bytes fl_off() — RESET = 0 or the watcher — abort without a single clock |
| `fpgaload.c` | `fl_shift` | `REG_WRITE` | 4 | configuration data write | ≤ FL_MAX (1 MB); every 64 bytes fl_off() — RESET = 0 or the watcher — abort without a single clock |
| `fpgaload.c` | `fl_shift` | `jtag_tick` | 5 | configuration data write | ≤ FL_MAX (1 MB); every 64 bytes fl_off() — RESET = 0 or the watcher — abort without a single clock |
| `fpgaload.c` | `fl_status` | `fl_dr32` | 1 | configuration load step | 0x41 + 32 bits |
| `fpgaload.c` | `fl_status` | `fl_ir` | 1 | configuration load step | 0x41 + 32 bits |
| `fpgaload.c` | `h_fl_load` | `fl_load` | 1 | POST /api/fpga/load | arm, crc, user; RESET = 0 — refusal; key pressed "for N ms" — 409 before touching the FPGA (key_ms_pressed, return 1, review S-2) |
| `fpgaload.c` | `h_fl_load` | `fl_restore_stock` | 1 | POST /api/fpga/load | arm, crc, user; RESET = 0 — refusal; key pressed "for N ms" — 409 before touching the FPGA (key_ms_pressed, return 1, review S-2) |
| `fpgaload.c` | `h_fl_load` | `key_rule_check` | 1 | POST /api/fpga/load | arm, crc, user; RESET = 0 — refusal; key pressed "for N ms" — 409 before touching the FPGA (key_ms_pressed, return 1, review S-2); hold key — key_rule_check at the end (rule 5.3) |
| `fpgaload.c` | `h_fl_reload` | `fl_ir` | 2 | POST /api/fpga/reload | RESET = 0 — refusal; 0x3C + 0x02 |
| `fpgaload.c` | `h_fl_reload` | `fl_read32` | 2 | POST /api/fpga/reload | RESET = 0 — refusal; 0x3C + 0x02 |
| `fpgaload.c` | `h_fl_reload` | `jtag_lines_free` | 1 | POST /api/fpga/reload | RESET = 0 — refusal; 0x3C + 0x02 |
| `fpgaload.c` | `h_fl_reload` | `jtag_lines_take` | 1 | POST /api/fpga/reload | RESET = 0 — refusal; 0x3C + 0x02 |
| `fpgaload.c` | `h_fl_reload` | `jtag_tick` | 2 | POST /api/fpga/reload | RESET = 0 — refusal; 0x3C + 0x02 |
| `fpgaload.c` | `h_fl_status` | `fl_read32` | 1 | GET /api/fpga/status | under the JTAG flag (fl_busy_take; busy — 409; return 1, review S-1); fl_read32 (RESET = 0 — not driven) |
| `fpgaspi.c` | `fs_cmd` | `fs_task (task)` | 1 | frame 8 (C4) from the processor | DSF1 reply — MISO window; LOAD — task fs_task |
| `fpgaspi.c` | `fs_cmd` | `sl_window_open` | 1 | frame 8 (C4) from the processor | DSF1 reply — MISO window; LOAD — task fs_task |
| `fpgaspi.c` | `fs_frame` | `fs_cmd` | 1 | frames 7/8 from the processor (CRC correct) | — |
| `fpgaspi.c` | `fs_press_if_on` | `btn_press_hold` | 1 | C4 LOAD | press as a hold only with RESET = 1 and no abort (vTaskSuspendAll); no deadline (S3 §5.4) |
| `fpgaspi.c` | `fs_task` | `fl_load` | 1 | C4 LOAD | key — as a hold (btn_press_hold, no deadline; key_ms not read); RESET watcher 1 ms aborts the load at RESET = 0 ≥ 2 ms (does not release the key); at the end — key_rule_check (rule 5.3); LOAD does not start while the key is pressed "for N ms" (key_ms_pressed — FS_E_BUSY, return 1) |
| `fpgaspi.c` | `fs_task` | `fl_read32` | 1 | C4 LOAD | key — as a hold (btn_press_hold, no deadline; key_ms not read); RESET watcher 1 ms aborts the load at RESET = 0 ≥ 2 ms (does not release the key); at the end — key_rule_check (rule 5.3); LOAD does not start while the key is pressed "for N ms" (key_ms_pressed — FS_E_BUSY, return 1) |
| `fpgaspi.c` | `fs_task` | `fl_restore_stock` | 1 | C4 LOAD | key — as a hold (btn_press_hold, no deadline; key_ms not read); RESET watcher 1 ms aborts the load at RESET = 0 ≥ 2 ms (does not release the key); at the end — key_rule_check (rule 5.3); LOAD does not start while the key is pressed "for N ms" (key_ms_pressed — FS_E_BUSY, return 1) |
| `fpgaspi.c` | `fs_task` | `fs_press_if_on` | 1 | C4 LOAD | key — as a hold (btn_press_hold, no deadline; key_ms not read); RESET watcher 1 ms aborts the load at RESET = 0 ≥ 2 ms (does not release the key); at the end — key_rule_check (rule 5.3); LOAD does not start while the key is pressed "for N ms" (key_ms_pressed — FS_E_BUSY, return 1) |
| `fpgaspi.c` | `fs_task` | `fs_watch_cb (timer handler)` | 1 | C4 LOAD | key — as a hold (btn_press_hold, no deadline; key_ms not read); RESET watcher 1 ms aborts the load at RESET = 0 ≥ 2 ms (does not release the key); at the end — key_rule_check (rule 5.3); LOAD does not start while the key is pressed "for N ms" (key_ms_pressed — FS_E_BUSY, return 1) |
| `fpgaspi.c` | `fs_task` | `key_rule_check` | 1 | C4 LOAD | RESET watcher 1 ms aborts the load at RESET = 0 ≥ 2 ms (does not release the key); at the end — key_rule_check (rule 5.3) |
| `lines.c` | `ESP_SYSTEM_INIT_FN` | `ln_early_pulls_off` | 1 | IDF startup, stage CORE, priority 0 (before app_main) | B-1: remove the TMS and CS pull-ups after chip reset; fallback for the early hook |
| `lines.c` | `__wrap_esp_mspi_pin_init` | `__real_esp_mspi_pin_init` | 1 | first mspi_init() call in call_start_cpu0 (earliest application point) | B-1: registers only (IRAM), remove the TMS and CS pull-ups, enable nothing |
| `lines.c` | `__wrap_esp_mspi_pin_init` | `ln_early_pulls_off` | 1 | first mspi_init() call in call_start_cpu0 (earliest application point) | B-1: registers only (IRAM), remove the TMS and CS pull-ups, enable nothing |
| `lines.c` | `ln_active_uncmd` | `ln_tms_pull_rule` | 1 | 1 ms timer | applies the TMS rule, then compares outputs and pull-ups with the commands |
| `lines.c` | `ln_early_pulls_off` | `gpio_ll_pullup_dis` | 2 | early hook | B-1 |
| `lines.c` | `ln_reset_isr` | `gpio_ll_matrix_out_default` | 1 | any RESET edge (M0.1-B, R-1; before 0.14.2 — falling edge), while the MISO window is under command (GPIO interrupt, IRAM) | M0.1 (#80): MISO from the SPI2 signal to GPIO after clearing the enable bit — pin released (like `pins_release_now`); window flag cleared; edge counter `s_ln_rst_edges` — on every entry |
| `lines.c` | `ln_reset_isr` | `gpio_ll_output_disable` | 4 | falling RESET edge while JTAG (3) is under command; any RESET edge while the MISO window (1, M0.1 #80, M0.1-B R-1) is under command (GPIO interrupt, IRAM) | M0-S (M-1): only disables the TCK/TMS/TDI outputs and sets the abort flag s_ln_jtag_abort; M0.1: MISO enable bit; works during a flash write and with the task preempted |
| `lines.c` | `ln_reset_isr` | `ln_tms_pull_rule` | 1 | every RESET edge (GPIO interrupt, IRAM) | rule Lin-7 in the same critical section; works during a flash write too |
| `lines.c` | `ln_tms_pull_apply` | `ln_tms_pull_rule` | 1 | start, end of JTAG, sleep, RESET edge, 1 ms timer | critical section |
| `lines.c` | `ln_tms_pull_rule` | `gpio_ll_pullup_dis` | 1 | TMS rule (Lin-7) | RESET = 0 — remove; RESET = 1 and TMS not under JTAG — enable |
| `lines.c` | `ln_tms_pull_rule` | `gpio_ll_pullup_en` | 1 | TMS rule (Lin-7) | RESET = 0 — remove; RESET = 1 and TMS not under JTAG — enable |
| `lines.c` | `ln_watch_cb` | `ln_active_uncmd` | 1 | 1 ms timer | counter "without a command" (Lin-5) |
| `lines.c` | `ln_watch_start` | `gpio_install_isr_service` | 1 | start (right after pins_safe) | RESET interrupt type — any edge; handler; 1 ms timer; does not change pins |
| `lines.c` | `ln_watch_start` | `gpio_isr_handler_add` | 1 | start (right after pins_safe) | RESET interrupt type — any edge; handler; 1 ms timer; does not change pins |
| `lines.c` | `ln_watch_start` | `gpio_set_intr_type` | 1 | start (right after pins_safe) | RESET interrupt type — any edge; handler; 1 ms timer; does not change pins |
| `lines.c` | `ln_watch_start` | `ln_reset_isr (name without a call)` | 1 | start (right after pins_safe) | RESET interrupt type — any edge; handler; 1 ms timer; does not change pins |
| `lines.c` | `ln_watch_start` | `ln_tms_pull_apply` | 1 | start (right after pins_safe) | RESET interrupt type — any edge; handler; 1 ms timer; does not change pins |
| `lines.c` | `ln_watch_start` | `ln_watch_cb (timer handler)` | 1 | start (right after pins_safe) | RESET interrupt type — any edge; handler; 1 ms timer; does not change pins |
| `main.c` | `__wrap_esp_panic_handler` | `__real_esp_panic_handler` | 1 | panic | release a second time |
| `main.c` | `__wrap_esp_panic_handler` | `pins_release_now` | 1 | panic | release a second time |
| `main.c` | `__wrap_panicHandler` | `__real_panicHandler` | 1 | crash interrupt (watchdogs) | release before IDF |
| `main.c` | `__wrap_panicHandler` | `panic_entry_release` | 1 | crash interrupt (watchdogs) | release before IDF |
| `main.c` | `__wrap_xt_unhandled_exception` | `__real_xt_unhandled_exception` | 1 | exception | release before IDF |
| `main.c` | `__wrap_xt_unhandled_exception` | `panic_entry_release` | 1 | exception | release before IDF |
| `main.c` | `app_main` | `ln_watch_start` | 1 | module start (every kind) | first operation; ln_watch_start — right after, before the network |
| `main.c` | `app_main` | `monitor_task (task)` | 1 | module start (every kind) | first operation; ln_watch_start — right after, before the network |
| `main.c` | `app_main` | `pins_safe` | 1 | module start (every kind) | first operation; ln_watch_start — right after, before the network |
| `main.c` | `btn_cmd_release` | `btn_release` | 1 | "release the key" command: frame 10 op 6, /api/button/release, /api/button?ms=0 | unconditionally (intentional power-off, S3 §5.4 item 4) |
| `main.c` | `btn_hold_ready` | `btn_off_cb (timer handler)` | 1 | before a press as a hold (C4 LOAD, /api/button?hold=1) | registers the RESET watcher (periodic 10 ms timer); does not touch pins |
| `main.c` | `btn_off_cb` | `btn_release` | 1 | 10 ms timer while a hold press is active | releases only at RESET = 0 for ≥ 5 s in a row (key_off_step; edges — RESET interrupt counter) |
| `main.c` | `btn_press` | `btn_timer_cb (timer handler)` | 1 | /api/button?ms=N | timer btn_timer_cb ≤ 600 000 ms |
| `main.c` | `btn_press` | `gpio_hold_dis` | 1 | /api/button?ms=N (only this; C4 LOAD presses btn_press_hold) | timer btn_timer_cb → btn_release after N ms (≤ 600 000, BTN_MAX_MS); the press is under the JTAG flag (btn_take); during a hold — 409; while pressed, no configuration load starts (key_ms_pressed: HTTP 409, C4 FS_E_BUSY — return 1) |
| `main.c` | `btn_press` | `gpio_set_direction` | 1 | /api/button?ms=N (only this; C4 LOAD presses btn_press_hold) | timer btn_timer_cb → btn_release after N ms (≤ 600 000, BTN_MAX_MS); the press is under the JTAG flag (btn_take); during a hold — 409; while pressed, no configuration load starts (key_ms_pressed: HTTP 409, C4 FS_E_BUSY — return 1) |
| `main.c` | `btn_press` | `gpio_set_level` | 1 | /api/button?ms=N (only this; C4 LOAD presses btn_press_hold) | timer btn_timer_cb → btn_release after N ms (≤ 600 000, BTN_MAX_MS); the press is under the JTAG flag (btn_take); during a hold — 409; while pressed, no configuration load starts (key_ms_pressed: HTTP 409, C4 FS_E_BUSY — return 1) |
| `main.c` | `btn_press` | `rtc_gpio_hold_dis` | 1 | /api/button?ms=N (only this; C4 LOAD presses btn_press_hold) | timer btn_timer_cb → btn_release after N ms (≤ 600 000, BTN_MAX_MS); the press is under the JTAG flag (btn_take); during a hold — 409; while pressed, no configuration load starts (key_ms_pressed: HTTP 409, C4 FS_E_BUSY — return 1) |
| `main.c` | `btn_press_hold` | `gpio_hold_dis` | 1 | C4 LOAD (fs_press_if_on), /api/button?hold=1 | RESET = 1 (caller); no deadline — released by key_rule_check, btn_cmd_release, btn_off_cb |
| `main.c` | `btn_press_hold` | `gpio_set_direction` | 1 | C4 LOAD (fs_press_if_on), /api/button?hold=1 | RESET = 1 (caller); no deadline — released by key_rule_check, btn_cmd_release, btn_off_cb |
| `main.c` | `btn_press_hold` | `gpio_set_level` | 1 | C4 LOAD (fs_press_if_on), /api/button?hold=1 | RESET = 1 (caller); no deadline — released by key_rule_check, btn_cmd_release, btn_off_cb |
| `main.c` | `btn_press_hold` | `rtc_gpio_hold_dis` | 1 | C4 LOAD (fs_press_if_on), /api/button?hold=1 | RESET = 1 (caller); no deadline — released by key_rule_check, btn_cmd_release, btn_off_cb |
| `main.c` | `btn_release` | `gpio_set_direction` | 1 | btn_timer_cb (press for N ms), btn_cmd_release (frame 10 op 6, /api/button/release, /api/button?ms=0), key_rule_check (rule 5.3 at the end of a load), btn_off_cb (RESET = 0 for ≥ 5 s in a row), sleep_now (only without a hold); fs_watch_cb does not release the key (M1-A) | pin — input, gate to ground |
| `main.c` | `btn_release` | `gpio_set_level` | 1 | btn_timer_cb (press for N ms), btn_cmd_release (frame 10 op 6, /api/button/release, /api/button?ms=0), key_rule_check (rule 5.3 at the end of a load), btn_off_cb (RESET = 0 for ≥ 5 s in a row), sleep_now (only without a hold); fs_watch_cb does not release the key (M1-A) | pin — input, gate to ground |
| `main.c` | `btn_timer_cb` | `btn_release` | 1 | press-for-N-ms timer | does not release a hold (s_btn_hold) |
| `main.c` | `crash_boot` | `esp_register_shutdown_handler` | 1 | start | esp_restart handler → pins_release_shutdown |
| `main.c` | `crash_boot` | `pins_release_shutdown (name without a call)` | 1 | start | esp_restart handler → pins_release_shutdown |
| `main.c` | `fan_load` | `fan_set` | 1 | start: fan level from NVS | PIN_FAN only |
| `main.c` | `fan_set` | `gpio_config` | 1 | fan (pin 7 — not a line to the device) | PIN_FAN only; ledc on a line to the device — violation (test) |
| `main.c` | `fan_set` | `ledc_channel_config` | 1 | fan (pin 7 — not a line to the device) | PIN_FAN only; ledc on a line to the device — violation (test) |
| `main.c` | `fan_set` | `ledc_stop` | 1 | fan (pin 7 — not a line to the device) | PIN_FAN only; ledc on a line to the device — violation (test) |
| `main.c` | `fan_set` | `ledc_timer_config` | 1 | fan (pin 7 — not a line to the device) | PIN_FAN only; ledc on a line to the device — violation (test) |
| `main.c` | `fan_update` | `fan_set` | 1 | supervisor every 2 s | PIN_FAN only |
| `main.c` | `h_button` | `btn_cmd_release` | 1 | POST /api/button?ms=N, ms=0, hold=1 | password; JTAG flag busy — 409 for any ms, including ms=0 (/api/button/release is unconditional — M-2); press under the JTAG flag (btn_take); hold — RESET = 1 and IDCODE; during a hold ms>0 — 409 |
| `main.c` | `h_button` | `btn_press` | 1 | POST /api/button (password) | ms outside 0…600000 — 400 without a press; JTAG flag busy — 409 (also for ms=0: only /api/button/release is unconditional, review M-2); during a hold — 409 |
| `main.c` | `h_button` | `btn_press_hold` | 1 | POST /api/button?ms=N, ms=0, hold=1 | password; JTAG flag busy — 409 for any ms, including ms=0 (/api/button/release is unconditional — M-2); press under the JTAG flag (btn_take); hold — RESET = 1 and IDCODE; during a hold ms>0 — 409 |
| `main.c` | `h_button` | `key_id_ok` | 1 | POST /api/button?ms=N, ms=0, hold=1 | password; JTAG flag busy — 409 for any ms, including ms=0 (/api/button/release is unconditional — M-2); press under the JTAG flag (btn_take); hold — RESET = 1 and IDCODE; during a hold ms>0 — 409 |
| `main.c` | `h_button_release` | `btn_cmd_release` | 1 | POST /api/button/release | password; unconditionally |
| `main.c` | `h_idcode` | `jtag_read_dr` | 1 | POST /api/jtag/idcode | RESET = 0 — 409; 4 reads; power-off between reads — not driven further (take) |
| `main.c` | `h_jtag_read` | `jtag_read_op` | 1 | POST /api/jtag/read | whitelist 0x11/0x13/0x41/0x01; bits 1…8192; half 1…50; RESET = 0 — 409 |
| `main.c` | `h_reboot` | `restart_later (task)` | 1 | POST /api/reboot | — |
| `main.c` | `h_setup_post` | `restart_later (task)` | 1 | T8: POST /api/setup, only in `NEVER SET UP` (the route is not registered in any other state) and only after the login choice — a password or "none" — is stored (the commit write); a foreign `Origin`/`Host` is refused before the body is read | once per start (with a login choice stored `auth_setup` refuses — scenarios `t8_setup`, `t8_setup_taken`); restart_later: waits for the end of the configuration load (≤ 610 s) and for the key release (no limit); esp_restart → pins_release_shutdown. Scenario `t8_setup`: exactly one restart task, no line driven at the restart |
| `main.c` | `jtag_clock` | `gpio_set_level` | 3 | JTAG clock (idcode) | same |
| `main.c` | `jtag_lines_free` | `gpio_set_direction` | 3 | end of any JTAG operation | inputs; TCK down; TMS — RESET rule (ln_tms_pull_apply) |
| `main.c` | `jtag_lines_free` | `gpio_set_pull_mode` | 1 | end of any JTAG operation | inputs; TCK down; TMS — RESET rule (ln_tms_pull_apply) |
| `main.c` | `jtag_lines_free` | `ln_tms_pull_apply` | 1 | end of any JTAG operation | inputs; TCK down; TMS — RESET rule (ln_tms_pull_apply) |
| `main.c` | `jtag_lines_take` | `gpio_hold_dis` | 1 | start of any JTAG operation | M0-A: RESET = 0 — lines not driven (s_ln_jtag_off++); gpio_reset_pin gives a pull-up for a moment (IDF gpio.c:462-480), FLOATING right after |
| `main.c` | `jtag_lines_take` | `gpio_reset_pin` | 1 | start of any JTAG operation | M0-A: RESET = 0 — lines not driven (s_ln_jtag_off++); gpio_reset_pin gives a pull-up for a moment (IDF gpio.c:462-480), FLOATING right after |
| `main.c` | `jtag_lines_take` | `gpio_set_direction` | 1 | start of any JTAG operation | M0-A: RESET = 0 — lines not driven (s_ln_jtag_off++); gpio_reset_pin gives a pull-up for a moment (IDF gpio.c:462-480), FLOATING right after |
| `main.c` | `jtag_lines_take` | `gpio_set_level` | 1 | start of any JTAG operation | M0-A: RESET = 0 — lines not driven (s_ln_jtag_off++); gpio_reset_pin gives a pull-up for a moment (IDF gpio.c:462-480), FLOATING right after |
| `main.c` | `jtag_lines_take` | `gpio_set_pull_mode` | 1 | start of any JTAG operation | M0-A: RESET = 0 — lines not driven (s_ln_jtag_off++); gpio_reset_pin gives a pull-up for a moment (IDF gpio.c:462-480), FLOATING right after |
| `main.c` | `jtag_lines_take` | `jtag_lines_free` | 1 | start of a JTAG operation, if the device turned off while the lines were driven | M0-S (M-1): release at once (towards "input") |
| `main.c` | `jtag_lines_take` | `rtc_gpio_hold_dis` | 1 | start of any JTAG operation | M0-A: RESET = 0 — lines not driven (s_ln_jtag_off++); gpio_reset_pin gives a pull-up for a moment (IDF gpio.c:462-480), FLOATING right after |
| `main.c` | `jtag_read_dr` | `jtag_clock` | 7 | /api/jtag/idcode | 64 bits + 14 clocks; ≤ 1 ms |
| `main.c` | `jtag_read_dr` | `jtag_lines_free` | 1 | /api/jtag/idcode | 64 bits + 14 clocks; ≤ 1 ms |
| `main.c` | `jtag_read_dr` | `jtag_lines_take` | 1 | /api/jtag/idcode | 64 bits + 14 clocks; ≤ 1 ms |
| `main.c` | `jtag_read_op` | `jtag_lines_free` | 2 | /api/jtag/read, fl_read32 | bits ≤ 8192, half ≤ 50 µs: ≤ 1.23 s (longest short operation) |
| `main.c` | `jtag_read_op` | `jtag_lines_take` | 1 | /api/jtag/read, fl_read32 | bits ≤ 8192, half ≤ 50 µs: ≤ 1.23 s (longest short operation) |
| `main.c` | `jtag_read_op` | `jtag_tick` | 15 | /api/jtag/read, fl_read32 | bits ≤ 8192, half ≤ 50 µs: ≤ 1.23 s (longest short operation) |
| `main.c` | `jtag_tick` | `gpio_set_level` | 4 | JTAG clock | only inside take…free; without take — changes only the output register |
| `main.c` | `key_id_ok` | `jtag_read_op` | 1 | rule 5.3, /api/button?hold=1 (JTAG flag held by the caller) | RESET = 0 — not driven (jtag_lines_take); IDCODE 32 bits |
| `main.c` | `key_rule_check` | `btn_release` | 1 | end of a configuration load (fs_task, h_fl_load) | IDCODE + SAMPLE 10 bits with RESET = 1; a RESET edge or a JTAG operation not issued between the snapshot before IDCODE and the end of SAMPLE — read not counted (return 1, M-3); releases only when pin 6 is an output at level 1 (key_rule_release) |
| `main.c` | `key_rule_check` | `jtag_read_op` | 1 | end of a configuration load (fs_task, h_fl_load) | IDCODE + SAMPLE 10 bits with RESET = 1; a RESET edge or a JTAG operation not issued between the snapshot before IDCODE and the end of SAMPLE — read not counted (return 1, M-3); releases only when pin 6 is an output at level 1 (key_rule_release) |
| `main.c` | `key_rule_check` | `key_id_ok` | 1 | end of a configuration load (fs_task, h_fl_load) | IDCODE + SAMPLE 10 bits with RESET = 1; a RESET edge or a JTAG operation not issued between the snapshot before IDCODE and the end of SAMPLE — read not counted (return 1, M-3); releases only when pin 6 is an output at level 1 (key_rule_release) |
| `main.c` | `monitor_task` | `esp_ota_mark_app_invalid_rollback_and_reboot` | 1 | supervisor every 2 s | rollback (300 s; waits while the key is pressed — M1-A), sleep (not during a key hold — M1-A) — only with JTAG free (fl_busy_take); no restart for lack of a network (M1-B, C3, R-32) |
| `main.c` | `monitor_task` | `sl_start` | 1 | supervisor every 2 s | rollback (300 s; waits while the key is pressed — M1-A), sleep (not during a key hold — M1-A) — only with JTAG free (fl_busy_take); no restart for lack of a network (M1-B, C3, R-32) |
| `main.c` | `monitor_task` | `sleep_now` | 1 | supervisor every 2 s | rollback (300 s; waits while the key is pressed — M1-A), sleep (not during a key hold — M1-A) — only with JTAG free (fl_busy_take); no restart for lack of a network (M1-B, C3, R-32) |
| `main.c` | `panic_entry_release` | `pins_release_now` | 1 | crash entry (vectors.S) | before IDF code in flash |
| `main.c` | `pins_release_now` | `gpio_ll_matrix_out_default` | 2 | crash, esp_restart | registers only (IRAM): key to ground → input; all lines — output disabled, GPIO signal; M0-A: TMS pull-up removed |
| `main.c` | `pins_release_now` | `gpio_ll_output_disable` | 2 | crash, esp_restart | registers only (IRAM): key to ground → input; all lines — output disabled, GPIO signal; M0-A: TMS pull-up removed |
| `main.c` | `pins_release_now` | `gpio_ll_pulldown_en` | 1 | crash, esp_restart | registers only (IRAM): key to ground → input; all lines — output disabled, GPIO signal; M0-A: TMS pull-up removed |
| `main.c` | `pins_release_now` | `gpio_ll_pullup_dis` | 1 | crash, esp_restart | registers only (IRAM): key to ground → input; all lines — output disabled, GPIO signal; M0-A: TMS pull-up removed |
| `main.c` | `pins_release_now` | `gpio_ll_set_level` | 1 | crash, esp_restart | registers only (IRAM): key to ground → input; all lines — output disabled, GPIO signal; M0-A: TMS pull-up removed |
| `main.c` | `pins_release_shutdown` | `pins_release_now` | 1 | esp_restart (shutdown handler) | — |
| `main.c` | `pins_safe` | `gpio_config` | 4 | module start | all lines — inputs without pulls; TCK down, key down (like the external resistors); TMS up only with RESET = 1; holds cleared after sleep |
| `main.c` | `pins_safe` | `gpio_hold_dis` | 1 | module start | all lines — inputs without pulls; TCK down, key down (like the external resistors); TMS up only with RESET = 1; holds cleared after sleep |
| `main.c` | `pins_safe` | `ln_tms_pull_apply` | 1 | module start | all lines — inputs without pulls; TCK down, key down (like the external resistors); TMS up only with RESET = 1; holds cleared after sleep |
| `main.c` | `pins_safe` | `rtc_gpio_deinit` | 5 | module start | all lines — inputs without pulls; TCK down, key down (like the external resistors); TMS up only with RESET = 1; holds cleared after sleep |
| `main.c` | `pins_safe` | `rtc_gpio_force_hold_dis_all` | 1 | module start | all lines — inputs without pulls; TCK down, key down (like the external resistors); TMS up only with RESET = 1; holds cleared after sleep |
| `main.c` | `pins_safe` | `rtc_gpio_hold_dis` | 1 | module start | all lines — inputs without pulls; TCK down, key down (like the external resistors); TMS up only with RESET = 1; holds cleared after sleep |
| `main.c` | `restart_later` | `esp_restart` | 1 | /api/reboot, after /update | waits for the end of the configuration load (JTAG flag) ≤ 610 s and, while the key is pressed (any kind), without a limit (M1-A, S3 §5.3); esp_restart → pins_release_shutdown |
| `main.c` | `sleep_now` | `btn_release` | 1 | supervisor: RESET = 0 ≥ 5 s, after the 120 s window | TMS — RESET rule; isolate TMS/TCK/TDO/key (on C5 — only LP pulls + hold); ext1 on RESET without pulls |
| `main.c` | `sleep_now` | `esp_deep_sleep_start` | 1 | supervisor: RESET = 0 ≥ 5 s, after the 120 s window | TMS — RESET rule; isolate TMS/TCK/TDO/key (on C5 — only LP pulls + hold); ext1 on RESET without pulls |
| `main.c` | `sleep_now` | `esp_sleep_enable_ext1_wakeup_io` | 1 | supervisor: RESET = 0 ≥ 5 s, after the 120 s window | TMS — RESET rule; isolate TMS/TCK/TDO/key (on C5 — only LP pulls + hold); ext1 on RESET without pulls |
| `main.c` | `sleep_now` | `fan_set` | 1 | supervisor: RESET = 0 ≥ 5 s, after the 120 s window | TMS — RESET rule; isolate TMS/TCK/TDO/key (on C5 — only LP pulls + hold); ext1 on RESET without pulls |
| `main.c` | `sleep_now` | `ln_tms_pull_apply` | 1 | supervisor: RESET = 0 ≥ 5 s, after the 120 s window | TMS — RESET rule; isolate TMS/TCK/TDO/key (on C5 — only LP pulls + hold); ext1 on RESET without pulls |
| `main.c` | `sleep_now` | `rtc_gpio_isolate` | 4 | supervisor: RESET = 0 ≥ 5 s, after the 120 s window | TMS — RESET rule; isolate TMS/TCK/TDO/key (on C5 — only LP pulls + hold); ext1 on RESET without pulls |
| `main.c` | `sleep_now` | `sl_stop` | 1 | supervisor: RESET = 0 ≥ 5 s, after the 120 s window | TMS — RESET rule; isolate TMS/TCK/TDO/key (on C5 — only LP pulls + hold); ext1 on RESET without pulls |
| `spilink.c` | `h_reset` | `gpio_set_direction` | 2 | POST /api/reset | open drain, 0; 100 ms; MISO window open or JTAG busy — 409 |
| `spilink.c` | `h_reset` | `gpio_set_level` | 1 | POST /api/reset | open drain, 0; 100 ms; MISO window open or JTAG busy — 409 |
| `spilink.c` | `h_spi_start` | `sl_start` | 1 | POST /api/spi/start | — |
| `spilink.c` | `h_spi_stop` | `sl_stop` | 1 | POST /api/spi/stop | during a configuration load — 409 |
| `spilink.c` | `sl_drv_free` | `spi_slave_free` | 1 | channel stop | pins not given to the driver (−1): IDF 5.5.6 does not touch pins (spi_common.c:745-757) |
| `spilink.c` | `sl_drv_free` | `spi_slave_queue_reset` | 1 | channel stop | pins not given to the driver (−1): IDF 5.5.6 does not touch pins (spi_common.c:745-757) |
| `spilink.c` | `sl_frame` | `fs_frame` | 1 | DSL1 frame with a correct CRC | wrong magic/CRC/length — no window |
| `spilink.c` | `sl_frame` | `sl_window_close` | 1 | frames 9–11 (M0-B) with the previous reply window open | only closes the window before a flash write (towards "input") |
| `spilink.c` | `sl_frame` | `sl_window_open` | 4 | reply to frames 1, 2, 5; frames 10, 11 (M0-B) | RESET = 0 or a flash write in progress — no window; 20 ms timer |
| `spilink.c` | `sl_lines_quiet` | `gpio_config` | 1 | channel stop, driver failure | CS, CLK, MOSI, MISO — inputs without pulls |
| `spilink.c` | `sl_queue` | `spi_slave_queue_trans` | 1 | frame receive | driver queue only, no pins |
| `spilink.c` | `sl_start` | `sl_start_locked` | 1 | supervisor (RESET = 1 ≥ 20 s), /api/spi/start | lock sl_ctl |
| `spilink.c` | `sl_start_locked` | `esp_rom_gpio_connect_in_signal` | 4 | channel start | RESET = 0 — refusal; driver without pins; SPI2 inputs through the matrix (gpio_matrix_in does not change the pin) |
| `spilink.c` | `sl_start_locked` | `sl_drv_free` | 2 | channel start | RESET = 0 — refusal; driver without pins; SPI2 inputs through the matrix (gpio_matrix_in does not change the pin) |
| `spilink.c` | `sl_start_locked` | `sl_lines_quiet` | 3 | channel start | RESET = 0 — refusal; driver without pins; SPI2 inputs through the matrix (gpio_matrix_in does not change the pin) |
| `spilink.c` | `sl_start_locked` | `sl_task (task)` | 1 | channel start | RESET = 0 — refusal; driver without pins; SPI2 inputs through the matrix (gpio_matrix_in does not change the pin) |
| `spilink.c` | `sl_start_locked` | `sl_timer_cb (timer handler)` | 1 | channel start | RESET = 0 — refusal; driver without pins; SPI2 inputs through the matrix (gpio_matrix_in does not change the pin) |
| `spilink.c` | `sl_start_locked` | `spi_slave_initialize` | 1 | channel start | RESET = 0 — refusal; driver without pins; SPI2 inputs through the matrix (gpio_matrix_in does not change the pin) |
| `spilink.c` | `sl_task` | `esp_rom_gpio_connect_in_signal` | 1 | SPI channel | RESET = 0 — end; SPI2 CS to a constant; inputs without pulls |
| `spilink.c` | `sl_task` | `sl_drv_free` | 1 | SPI channel | RESET = 0 — end; SPI2 CS to a constant; inputs without pulls |
| `spilink.c` | `sl_task` | `sl_frame` | 1 | SPI channel | RESET = 0 — end; SPI2 CS to a constant; inputs without pulls |
| `spilink.c` | `sl_task` | `sl_lines_quiet` | 1 | SPI channel | RESET = 0 — end; SPI2 CS to a constant; inputs without pulls |
| `spilink.c` | `sl_task` | `sl_window_close` | 2 | SPI channel | RESET = 0 — end; SPI2 CS to a constant; inputs without pulls |
| `spilink.c` | `sl_task` | `spi_slave_get_trans_result` | 1 | SPI channel | RESET = 0 — end; SPI2 CS to a constant; inputs without pulls |
| `spilink.c` | `sl_timer_cb` | `sl_window_close` | 1 | MISO window timer | 20 ms |
| `spilink.c` | `sl_window_close` | `gpio_ll_matrix_out_default` | 1 | reply read, 20 ms timer, frames 9–11, reopening, channel stop | M0.1 (#71): second step, after clearing the enable bit — pin released, no output by GPIO register level |
| `spilink.c` | `sl_window_close` | `gpio_ll_output_disable` | 1 | reply read, 20 ms timer, frames 9–11, reopening, channel stop | M0.1 (#71): first step (enable_w1tc), while SPI2 drives the pin |
| `spilink.c` | `sl_window_close` | `gpio_set_direction` | 1 | reply read, 20 ms timer, frames 9–11, reopening, channel stop | third step: input (does not enable the output, §2) |
| `spilink.c` | `sl_window_open` | `esp_rom_gpio_connect_out_signal` | 1 | reply to frames 1, 2, 5, 8, 10, 11 | M0.1: under lock s_ln_mux, only with RESET = 1 (read right here) and the window flag open; M0.1-B (R-1, #84): and only if the RESET edge counter `s_ln_rst_edges` equals the snapshot `s_sl_rst0` — the snapshot of this buffer taken when the transfer into it was armed (`sl_post_setup`, driver `post_setup_cb`), i.e. before the frame was received (otherwise the window does not open, counter `win_edge`); and only if the GPIO interrupt service is installed (`s_ln_isr_err == ESP_OK`, review B2-2; otherwise counter `win_noisr`); M0.2 (#89, #106): and only if ≤ SL_REPLY_AGE_US = 1 000 000 µs passed since the end of the request frame transfer (`s_sl_rx_end` = `s_sl_t_end[]` of this buffer, `post_trans_cb`) — the time is read under the same lock (otherwise counter `win_late`); ROM — first select SPI2, then W1TS (§2); timer SL_WINDOW_US = 20 ms |
| `spilink.c` | `sl_window_open` | `gpio_set_direction` | 1 | reply to frames 1, 2, 5, 8, 10, 11 | M0.1 (#71): `GPIO_MODE_INPUT` — initial state (GPIO, input, output disabled) before connecting SPI2 |
| `spilink.c` | `sl_window_open` | `sl_window_close` | 1 | repeated request with the window open | M0.1 (#79): after `esp_timer_stop` — the previous window closes, the new one gets its own 20 ms |
| `upd_esp.c` | `upd_port_restart` | `restart_later (task)` | 1 | "apply" by frame 10 (or HTTP under the exception) after selecting the partition | restart_later: waits for the end of the configuration load (≤ 610 s) and for the key release (no limit, M1-A); the lines are released by the shutdown handler pins_release_shutdown |
| `upd_esp.c` | `upd_restart_req` | `upd_restart_task (task)` | 1 | M0.2 (#85): frame 10 op 5 "module restart" (S3 §9.2), only from `upd_op5` (`upd_sl_frame`, frame 10 with `len` ≥ 16 and op 5, under `upd_lock`) when `upd_restart_check` = OK — no receive/probe/"apply"/READY image/firmware trial/HTTP receive, no configuration load, key not pressed | one task per module start (`s_upd_rst_req`); a repeated op 5 — no new task |
| `upd_esp.c` | `upd_restart_task` | `restart_later` | 1 | M0.2: task on frame 10 op 5 | 100 ms + 500 ms (restart_later) from frame parsing — no earlier than 0.5 s after the reply (window ≤ 20 ms); then as restart_later: waits for the end of the configuration load ≤ 610 s and for the key release without a limit (M1-A), esp_restart → pins_release_shutdown (all lines — inputs; the key is released by then) |
| `upd_esp.c` | `upd_sl_frame` | `btn_cmd_release` | 1 | frame 10 op 6 "release the key" (CRC correct, len ≥ 16) | unconditionally (S3 §5.4 item 4); before the update logic lock |
<!-- lines:end -->

## 3b. Code places — object code (the main check, review of M0 S-2)

Object of the main component (`build_c5/esp-idf/main/CMakeFiles/__idf_main.dir/main.c.obj`, toolchain esp-14.2.0_20260121, -O2):
function → symbol or address to which its code has a relocation or a `lui` with the base of the GPIO registers (0x60091), IO_MUX
(0x60090), PMU (0x600b0), LP_AON (0x600b1), LP_IO_MUX/LP_GPIO (0x600b4). Inlined functions show up in their callers
(`ln_tms_pull_rule` — in `ln_tms_pull_apply`, `pins_safe`/`ln_watch_start` — in `app_main`, `sleep_now` — in `monitor_task`).
A register reference is a read or a write (the object does not tell them apart: for example, `h_status` only reads `GPIO_ENABLE_REG`).
When the compiler or flags change (names `.isra.0`, `.part.0`, the set of inlined functions) the table is compiled again
(`check_lines.py --dump-obj`), with every new item analysed.

<!-- obj:begin -->
| function | symbol | note |
|---|---|---|
| `__esp_system_init_fn_ln_early_init` | `IO_MUX` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `__wrap_esp_mspi_pin_init` | `IO_MUX` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `__wrap_esp_mspi_pin_init` | `__real_esp_mspi_pin_init` | call / reference |
| `__wrap_esp_panic_handler` | `GPIO` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `__wrap_esp_panic_handler` | `IO_MUX` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `__wrap_esp_panic_handler` | `__real_esp_panic_handler` | call / reference |
| `__wrap_panicHandler` | `GPIO` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `__wrap_panicHandler` | `IO_MUX` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `__wrap_panicHandler` | `__real_panicHandler` | call / reference |
| `__wrap_xt_unhandled_exception` | `GPIO` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `__wrap_xt_unhandled_exception` | `IO_MUX` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `__wrap_xt_unhandled_exception` | `__real_xt_unhandled_exception` | call / reference |
| `app_main` | `esp_register_shutdown_handler` | call / reference |
| `app_main` | `gpio_config` | call / reference |
| `app_main` | `gpio_hold_dis` | call / reference |
| `app_main` | `gpio_install_isr_service` | call / reference |
| `app_main` | `gpio_isr_handler_add` | call / reference |
| `app_main` | `gpio_set_intr_type` | call / reference |
| `app_main` | `ln_reset_isr` | call / reference |
| `app_main` | `ln_tms_pull_apply` | call / reference |
| `app_main` | `ln_watch_cb` | call / reference |
| `app_main` | `monitor_task` | call / reference |
| `app_main` | `pins_release_shutdown` | call / reference |
| `app_main` | `rtc_gpio_deinit` | call / reference |
| `app_main` | `rtc_gpio_force_hold_dis_all` | call / reference |
| `app_main` | `rtc_gpio_hold_dis` | call / reference |
| `btn_cmd_release` | `gpio_set_direction` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `btn_cmd_release` | `gpio_set_level` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `btn_hold_ready` | `btn_off_cb` | call / reference |
| `btn_off_cb` | `gpio_set_direction` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `btn_off_cb` | `gpio_set_level` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `btn_press_hold` | `gpio_hold_dis` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `btn_press_hold` | `gpio_set_direction` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `btn_press_hold` | `gpio_set_level` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `btn_press_hold` | `rtc_gpio_hold_dis` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `btn_timer_cb` | `gpio_set_direction` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `btn_timer_cb` | `gpio_set_level` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `fan_set.isra.0` | `gpio_config` | call / reference |
| `fan_set.isra.0` | `ledc_channel_config` | call / reference |
| `fan_set.isra.0` | `ledc_stop` | call / reference |
| `fan_set.isra.0` | `ledc_timer_config` | call / reference |
| `fl_cfg_off` | `fl_dr32` | call / reference |
| `fl_dr32` | `gpio_set_level` | call / reference |
| `fl_ir.isra.0` | `gpio_set_level` | call / reference |
| `fl_load` | `fl_cfg_off` | call / reference |
| `fl_load` | `fl_dr32` | call / reference |
| `fl_load` | `fl_read32` | call / reference |
| `fl_load` | `gpio_set_level` | call / reference |
| `fl_load` | `jtag_lines_free` | call / reference |
| `fl_load` | `address 0x60091xxx` | GPIO register address by a lui instruction (REG_READ/REG_WRITE; read and/or write) |
| `fl_read32` | `jtag_read_op` | call / reference |
| `fl_reply.isra.0` | `address 0x60091xxx` | GPIO register address by a lui instruction (REG_READ/REG_WRITE; read and/or write) |
| `fl_restore_stock` | `fl_read32` | call / reference |
| `fl_restore_stock` | `gpio_set_level` | call / reference |
| `fl_restore_stock` | `jtag_lines_free` | call / reference |
| `fs_task` | `btn_press_hold` | call / reference |
| `fs_task` | `fl_load` | call / reference |
| `fs_task` | `fl_read32` | call / reference |
| `fs_task` | `fl_restore_stock` | call / reference |
| `fs_task` | `fs_watch_cb` | call / reference |
| `fs_task` | `key_rule_check` | call / reference |
| `h_button` | `btn_cmd_release` | call / reference |
| `h_button` | `btn_press_hold` | call / reference |
| `h_button` | `btn_timer_cb` | call / reference |
| `h_button` | `gpio_hold_dis` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `h_button` | `gpio_set_direction` | call / reference |
| `h_button` | `gpio_set_level` | call / reference |
| `h_button` | `key_id_ok` | call / reference |
| `h_button` | `rtc_gpio_hold_dis` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `h_button_release` | `btn_cmd_release` | call / reference |
| `h_fl_load` | `fl_load` | call / reference |
| `h_fl_load` | `fl_restore_stock` | call / reference |
| `h_fl_load` | `key_rule_check` | call / reference |
| `h_fl_reload` | `fl_read32` | call / reference |
| `h_fl_reload` | `gpio_set_level` | call / reference |
| `h_fl_reload` | `jtag_lines_free` | call / reference |
| `h_fl_status` | `fl_read32` | call / reference |
| `h_idcode` | `gpio_set_level` | call / reference |
| `h_idcode` | `jtag_lines_free` | call / reference |
| `h_idcode` | `address 0x60091xxx` | GPIO register address by a lui instruction (REG_READ/REG_WRITE; read and/or write) |
| `h_jtag_read` | `jtag_read_op` | call / reference |
| `h_jtag_read` | `address 0x60091xxx` | GPIO register address by a lui instruction (REG_READ/REG_WRITE; read and/or write) |
| `h_reboot` | `restart_later` | call / reference |
| `h_setup_post` | `restart_later` | T8: restart after the first setup (task restart_later), as `h_reboot` |
| `h_reset` | `gpio_set_direction` | call / reference |
| `h_reset` | `gpio_set_level` | call / reference |
| `h_spi_start` | `sl_start_locked` | call / reference |
| `h_spi_stat` | `address 0x60091xxx` | GPIO register address by a lui instruction (REG_READ/REG_WRITE; read and/or write) |
| `h_spi_stop` | `sl_stop` | call / reference |
| `h_status.part.0` | `address 0x60091xxx` | GPIO register address by a lui instruction (REG_READ/REG_WRITE; read and/or write) |
| `h_test_panic` | `GPIO` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `h_test_panic` | `address 0x60091xxx` | GPIO register address by a lui instruction (REG_READ/REG_WRITE; read and/or write) |
| `jtag_lines_free` | `gpio_set_direction` | call / reference |
| `jtag_lines_free` | `gpio_set_pull_mode` | call / reference |
| `jtag_lines_free` | `ln_tms_pull_apply` | call / reference |
| `jtag_lines_take.part.0` | `gpio_hold_dis` | call / reference |
| `jtag_lines_take.part.0` | `gpio_reset_pin` | call / reference |
| `jtag_lines_take.part.0` | `gpio_set_direction` | call / reference |
| `jtag_lines_take.part.0` | `gpio_set_level` | call / reference |
| `jtag_lines_take.part.0` | `gpio_set_pull_mode` | call / reference |
| `jtag_lines_take.part.0` | `jtag_lines_free` | M0-S (M-1): the device turned off while the lines were driven — release |
| `jtag_lines_take.part.0` | `rtc_gpio_hold_dis` | call / reference |
| `jtag_read_op` | `gpio_set_level` | call / reference |
| `jtag_read_op` | `jtag_lines_free` | call / reference |
| `key_id_ok` | `jtag_read_op` | call / reference |
| `key_rule_check` | `gpio_set_direction` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `key_rule_check` | `gpio_set_level` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `key_rule_check` | `jtag_read_op` | call / reference |
| `key_rule_check` | `key_id_ok` | call / reference |
| `ln_pull_mask` | `GPIO` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `ln_pull_mask` | `IO_MUX` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `ln_reset_isr` | `GPIO` | M0-S (M-1): read RESET, disable the JTAG outputs (gpio_ll_output_disable), TMS rule |
| `ln_reset_isr` | `IO_MUX` | TMS pull-up rule (gpio_ll_pullup_en/dis — IO_MUX.fun_wpu) |
| `ln_tms_pull_apply` | `GPIO` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `ln_tms_pull_apply` | `IO_MUX` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `ln_watch_cb` | `GPIO` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `ln_watch_cb` | `IO_MUX` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `ln_watch_cb` | `address 0x60091xxx` | GPIO register address by a lui instruction (REG_READ/REG_WRITE; read and/or write) |
| `monitor_task` | `esp_deep_sleep_start` | call / reference |
| `monitor_task` | `esp_ota_mark_app_invalid_rollback_and_reboot` | call / reference |
| `monitor_task` | `esp_sleep_enable_ext1_wakeup_io` | call / reference |
| `monitor_task` | `gpio_set_direction` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `monitor_task` | `gpio_set_level` | IDF call (key pin PIN_BTN; inlined btn_release/btn_press_hold) |
| `monitor_task` | `ln_tms_pull_apply` | call / reference |
| `monitor_task` | `rtc_gpio_isolate` | call / reference |
| `monitor_task` | `sl_start_locked` | call / reference |
| `monitor_task` | `sl_stop` | call / reference |
| `pins_release_shutdown` | `GPIO` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `pins_release_shutdown` | `IO_MUX` | GPIO/IO_MUX registers through gpio_ll (read and/or write) |
| `pins_release_shutdown` | `address 0x60091xxx` | GPIO register address by a lui instruction (REG_READ/REG_WRITE; read and/or write) |
| `restart_later` | `esp_restart` | call / reference |
| `sl_back` | `spi_slave_queue_trans` | call / reference |
| `sl_start_locked` | `esp_rom_gpio_connect_in_signal` | call / reference |
| `sl_start_locked` | `gpio_config` | call / reference |
| `sl_start_locked` | `sl_task` | call / reference |
| `sl_start_locked` | `sl_timer_cb` | call / reference |
| `sl_start_locked` | `spi_slave_free` | call / reference |
| `sl_start_locked` | `spi_slave_initialize` | call / reference |
| `sl_start_locked` | `spi_slave_queue_reset` | call / reference |
| `sl_start_locked` | `address 0x60091xxx` | GPIO register address by a lui instruction (REG_READ/REG_WRITE; read and/or write) |
| `sl_task` | `GPIO` | M0.1: inlined `sl_window_close` — gpio_ll_output_disable, gpio_ll_matrix_out_default (MISO) |
| `sl_task` | `btn_cmd_release` | call / reference |
| `sl_task` | `esp_rom_gpio_connect_in_signal` | call / reference |
| `sl_task` | `fs_task` | call / reference |
| `sl_task` | `gpio_config` | call / reference |
| `sl_task` | `gpio_set_direction` | call / reference |
| `sl_task` | `sl_window_open` | call / reference |
| `sl_task` | `spi_slave_free` | call / reference |
| `sl_task` | `spi_slave_get_trans_result` | call / reference |
| `sl_task` | `spi_slave_queue_reset` | call / reference |
| `sl_task` | `spi_slave_queue_trans` | call / reference |
| `sl_task` | `upd_restart_task` | M0.2 (#85): frame 10 op 5 — restart task (xTaskCreate in `upd_restart_req`, inlined via `upd_sl_frame` → `upd_op5`) |
| `sl_task` | `address 0x60091xxx` | GPIO register address by a lui instruction (REG_READ/REG_WRITE; read and/or write) |
| `sl_timer_cb` | `GPIO` | M0.1: inlined `sl_window_close` — gpio_ll_output_disable, gpio_ll_matrix_out_default (MISO) |
| `sl_timer_cb` | `gpio_set_direction` | call / reference |
| `sl_window_open` | `GPIO` | M0.1: read RESET (gpio_ll_get_level) under the lock; inlined `sl_window_close` on reopening |
| `sl_window_open` | `esp_rom_gpio_connect_out_signal` | call / reference |
| `sl_window_open` | `gpio_set_direction` | call / reference |
| `upd_port_restart` | `restart_later` | M0-B: restart after "apply" (task restart_later) |
| `upd_restart_task` | `restart_later` | M0.2: 100 ms, then restart_later (500 ms, end of the configuration load, esp_restart) |
<!-- obj:end -->

## 3c. Forbidden patterns in the source (M0-S, repeated review of M0-A, S-1 (a))

`check_lines.py` refuses on **any** occurrence in `main/*.c, *.h` (outside comments and strings): `DR_REG_*_BASE`,
`asm`/`__asm__`, `&GPIO`/`&IO_MUX`/`&LP_*` (and `&RTCIO`, `&PMU`), a cast to `volatile <type> *`, a numeric peripheral address
`0x60xxxxxx` (also with a `u`/`l` suffix), **any cast to a pointer `(T *)`** (an integer, including one computed at run time,
cannot be told from a pointer by the text — so only the places in the table are allowed; an implicit "integer → pointer" without a cast is a
GCC 14 compile error), `typeof(GPIO|IO_MUX|LP_*)` (review of the M0 merge, pins S-2) — except the places in this table, each with
a reason. A new place or a different count — refusal.
What catches what does not land here: a call of `gpio_ll_*` and of any pin function — §3 (new place) and §3b (new reference in
the object); a write to an address assembled from numbers (`(0x6009 << 16) | 0x38`) — `lui 0x60091` in the object (§3b); a new IDF
or ROM function — §3d.

<!-- forbid:begin -->
| file | function | pattern | count | reason |
|---|---|---|---|---|
| `cfg_logic.c` | `cfg_frame11` | `(T *) cast to a pointer` | 4 | `(const char *)p + 12/44` — pointer into the received frame 11 buffer (bytes → chars); T8: the fourth — `(const char *)p + 44` for `op` 4 (admin password, layout of `op` 2) |
| `fpgaload.c` | `h_fl_upload` | `(T *) cast to a pointer` | 1 | `(char *)s_fl_buf + got` — receive buffer of the configuration file (malloc) |
| `fpgaspi.c` | `fs_cmd` | `(T *) cast to a pointer` | 1 | `(uint32_t *)s_sl_tx` — SPI reply buffer (static array) |
| `lines.c` | `ln_early_pulls_off` | `&GPIO/&IO_MUX/&LP_*` | 2 | argument `gpio_ll_pullup_dis(&GPIO, …)` (B-1: removing the TMS, CS pull-ups); places — §3, §3b |
| `lines.c` | `ln_pull_mask` | `&GPIO/&IO_MUX/&LP_*` | 1 | argument `gpio_ll_get_io_config(&GPIO, …)` — read only (Lin-5) |
| `lines.c` | `ln_reset_isr` | `&GPIO/&IO_MUX/&LP_*` | 6 | argument `gpio_ll_get_level`/`gpio_ll_output_disable`/`gpio_ll_matrix_out_default(&GPIO, …)` in the RESET interrupt (M-1; M0.1 #80 — MISO; M0.1-B: the RESET level read in the MISO branch removed — was 7); places — §3 |
| `lines.c` | `ln_sl_status` | `(T *) cast to a pointer` | 1 | `(const uint8_t *)&r[14]` — address of a reply element for the CRC |
| `lines.c` | `ln_tms_pull_rule` | `&GPIO/&IO_MUX/&LP_*` | 3 | argument `gpio_ll_get_level`/`gpio_ll_pullup_en/dis(&GPIO, …)` — TMS rule (Lin-7) |
| `main.c` | `(outside a function)` | `(T *) cast to a pointer` | 1 | not a cast: parameter list of a function pointer `(*body)(httpd_req_t *)` in `flash_wr_wrap` |
| `main.c` | `(outside a function)` | `asm` | 6 | symbol names of the embedded files `index.html`, (T8) `setup.html` and (return 2) `login.html` (`asm("_binary_index_html_start")`, `…_end`, `asm("_binary_setup_html_start")`, `…_end`, `asm("_binary_login_html_start")`, `…_end`), not instructions |
| `main.c` | `crash_crc` | `(T *) cast to a pointer` | 1 | `(const uint32_t *)c` — pointer to the crash record in RTC memory (static structure) |
| `main.c` | `h_scan` | `(T *) cast to a pointer` | 1 | `(char *)recs[i].ssid` — field of the scan record array |
| `main.c` | `ap_cfg_check` | `(T *) cast to a pointer` | 3 | M1-B: `(char *)c.ap.password/ssid`, `(char *)s_ap_cfg.ap.ssid` — fields of the wifi_config_t structure (access point settings check, C6) |
| `main.c` | `net_status_json` | `(T *) cast to a pointer` | 2 | M1-B: `(char *)s_ap_cfg.ap.ssid` — structure field (network state) |
| `main.c` | `h_test_panic` | `&GPIO/&IO_MUX/&LP_*` | 1 | argument `gpio_ll_get_level(&GPIO, PIN_BTN)` — read only (check before a crash) |
| `main.c` | `h_test_panic` | `(T *) cast to a pointer` | 1 | test crash `/api/test/panic`: `(volatile uint32_t *)0x0fc0bf3fu` — read at an address outside the peripherals (access exception), no write is made |
| `main.c` | `h_test_panic` | `(volatile … *)` | 1 | test crash `/api/test/panic`: read at address 0x0fc0bf3f (not a peripheral) — access exception |
| `main.c` | `h_udp` | `(T *) cast to a pointer` | 1 | `(struct sockaddr *)&to` — address of a local sockaddr_in for sendto |
| `main.c` | `pins_release_now` | `&GPIO/&IO_MUX/&LP_*` | 7 | argument `gpio_ll_*(&GPIO, …)` on a crash — releasing the lines (Lin-3); places — §3 |
| `main.c` | `sta_apply` | `(T *) cast to a pointer` | 2 | `(char *)wc.sta.ssid/password` — fields of the wifi_config_t structure |
| `main.c` | `h_setup_get` | `(T *) cast to a pointer` | 1 | T8: `(char *)s_ap_cfg.ap.ssid` — structure field (name of the setup network in `GET /api/setup`) |
| `main.c` | `wifi_start` | `(T *) cast to a pointer` | 4 | `(char *)s_ap_cfg.ap.ssid/password` — fields of the wifi_config_t structure; T8: the password is copied in two places (published one in `NEVER SET UP`, stored one in `SET UP`) |
| `spilink.c` | `sl_frame` | `(T *) cast to a pointer` | 4 | `(const uint32_t *)p`, `(uint32_t *)s_sl_tx` — received frame and reply buffer |
| `spilink.c` | `sl_pattern` | `(T *) cast to a pointer` | 1 | `(const uint32_t *)(p + 16)` — data of the received frame |
| `spilink.c` | `sl_start_locked` | `(T *) cast to a pointer` | 2 | `(uint32_t *)s_sl_tx`; `sizeof(spi_slave_transaction_t *)` (not a cast) |
| `spilink.c` | `sl_tcp_task` | `(T *) cast to a pointer` | 1 | `(struct sockaddr *)&a` — bind of a local sockaddr_in |
| `spilink.c` | `sl_window_close` | `&GPIO/&IO_MUX/&LP_*` | 2 | M0.1 (#71): argument `gpio_ll_output_disable`/`gpio_ll_matrix_out_default(&GPIO, PIN_MISO)` — window close like `pins_release_now`; places — §3 |
| `spilink.c` | `sl_window_open` | `&GPIO/&IO_MUX/&LP_*` | 1 | M0.1 (#80): argument `gpio_ll_get_level(&GPIO, PIN_RESET)` — read only under lock s_ln_mux |
| `upd_esp.c` | `upd_http_update` | `(T *) cast to a pointer` | 1 | `(char *)buf + got` — image receive buffer (static array) |
| `wtest.c` | `h_wifi_phy` | `(T *) cast to a pointer` | 1 | `(char *)ap.ssid` — structure field |
| `wtest.c` | `wt_fill` | `(T *) cast to a pointer` | 1 | `(uint32_t *)buf` — test data buffer |
| `wtest.c` | `wt_fwd_dps2` | `(T *) cast to a pointer` | 1 | `(struct sockaddr *)&s_wt.to` — recipient address |
| `wtest.c` | `wt_fwd_udp` | `(T *) cast to a pointer` | 2 | `(uint32_t *)(d + off - WT_HDR)` — header in the forwarding buffer; `(struct sockaddr *)&s_wt.to` |
| `wtest.c` | `wt_spi_forward` | `(T *) cast to a pointer` | 2 | `(struct sockaddr *)&s_wt.to`, `(uint8_t *)t->rx_buffer + 4` — recipient address, SPI transfer buffer |
| `wtest.c` | `wt_tcp` | `(T *) cast to a pointer` | 1 | `(struct sockaddr *)&s_wt.to` — recipient address |
| `wtest.c` | `wt_udp` | `(T *) cast to a pointer` | 2 | `(uint32_t *)buf`, `(struct sockaddr *)&s_wt.to` — buffer and recipient address |
<!-- forbid:end -->

## 3d. External symbols of the main component objects — frozen list (M0-S, S-1 (c))

All external undefined symbols `nm -u` of the objects `main.c.obj`, `upd_logic.c.obj`, `cfg_logic.c.obj`, `auth_logic.c.obj` (T8) (without references between
them). A new symbol — refusal until the list is reviewed (a new library function may change pins); a vanished one — too.
Review: `check_lines.py --dump-nmu`, analysis of every new symbol from the IDF 5.5.6 source and an entry in §2. Symbols: 241 (return 2: + 6, − 1, see the revision paragraph; before it 236 — T8: 232 of build 0.15.0 + `_binary_setup_html_start`, `_binary_setup_html_end`; first setup in one pass: + `esp_wifi_scan_stop`, `esp_wifi_clear_ap_list`).

<!-- nmu:begin -->
| symbol | what it is |
|---|---|
| `GPIO` | **pins**: registers (through `gpio_ll_*`) — §2, §3b |
| `IO_MUX` | **pins**: registers (through `gpio_ll_*`) — §2, §3b |
| `IP_EVENT` | network |
| `WIFI_EVENT` | network |
| `__addsf3` | C library / other, does not touch pins |
| `__divdf3` | C library / other, does not touch pins |
| `__divdi3` | C library / other, does not touch pins |
| `__errno` | C library / other, does not touch pins |
| `__extendsfdf2` | C library / other, does not touch pins |
| `__fixsfsi` | C library / other, does not touch pins |
| `__floatdidf` | C library / other, does not touch pins |
| `__floatsidf` | C library / other, does not touch pins |
| `__floatundidf` | C library / other, does not touch pins |
| `__floatunsidf` | C library / other, does not touch pins |
| `__gesf2` | C library / other, does not touch pins |
| `__gtdf2` | C library / other, does not touch pins |
| `__gtsf2` | C library / other, does not touch pins |
| `__lesf2` | C library / other, does not touch pins |
| `__mulsf3` | C library / other, does not touch pins |
| `__real_esp_mspi_pin_init` | **crash path / early hook** (-Wl,--wrap) — §2 |
| `__real_esp_panic_handler` | **crash path / early hook** (-Wl,--wrap) — §2 |
| `__real_panicHandler` | **crash path / early hook** (-Wl,--wrap) — §2 |
| `__real_xt_unhandled_exception` | **crash path / early hook** (-Wl,--wrap) — §2 |
| `__udivdi3` | C library / other, does not touch pins |
| `_binary_index_html_end` | C library / other, does not touch pins |
| `_binary_index_html_start` | C library / other, does not touch pins |
| `_binary_login_html_end` | return 2: end of the embedded login page `login.html` (data, `EMBED_TXTFILES`); does not touch pins |
| `_binary_login_html_start` | return 2: start of the embedded login page `login.html` (data); does not touch pins |
| `_binary_setup_html_end` | T8: end of the embedded first-setup page `setup.html` (data, `EMBED_TXTFILES`); does not touch pins |
| `_binary_setup_html_start` | T8: start of the embedded first-setup page `setup.html` (data); does not touch pins |
| `_esp_error_check_failed` | C library / other, does not touch pins |
| `atoi` | C library / other, does not touch pins |
| `cJSON_AddArrayToObject` | JSON |
| `cJSON_AddBoolToObject` | JSON |
| `cJSON_AddItemToArray` | JSON |
| `cJSON_AddNumberToObject` | JSON |
| `cJSON_AddObjectToObject` | JSON |
| `cJSON_AddRawToObject` | JSON |
| `cJSON_AddStringToObject` | JSON |
| `cJSON_CreateArray` | JSON |
| `cJSON_CreateObject` | JSON |
| `cJSON_CreateString` | JSON |
| `cJSON_Delete` | JSON |
| `cJSON_GetObjectItem` | JSON |
| `cJSON_IsString` | JSON |
| `cJSON_Parse` | JSON |
| `cJSON_PrintUnformatted` | JSON |
| `calloc` | memory |
| `close` | C library / other, does not touch pins |
| `esp_app_get_description` | C library / other, does not touch pins |
| `esp_core_dump_image_erase` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `esp_core_dump_image_get` | flash read |
| `esp_deep_sleep_start` | **pins** during sleep — §2 |
| `esp_err_to_name` | C library / other, does not touch pins |
| `esp_event_handler_register` | network |
| `esp_event_loop_create_default` | network |
| `esp_flash_read` | flash read |
| `esp_get_free_heap_size` | memory |
| `esp_get_minimum_free_heap_size` | memory |
| `esp_image_get_metadata` | flash read |
| `esp_ip4addr_ntoa` | network |
| `esp_log` | time, log |
| `esp_log_level_set` | time, log |
| `esp_log_set_vprintf` | time, log |
| `esp_log_timestamp` | time, log |
| `esp_netif_create_default_wifi_ap` | network |
| `esp_netif_create_default_wifi_sta` | network |
| `esp_netif_get_ip_info` | network |
| `esp_netif_init` | network |
| `esp_netif_set_hostname` | network |
| `esp_ota_abort` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `esp_ota_begin` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `esp_ota_end` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `esp_ota_get_next_update_partition` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `esp_ota_get_running_partition` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `esp_ota_get_state_partition` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `esp_ota_mark_app_invalid_rollback_and_reboot` | **restart** — §2 |
| `esp_ota_mark_app_valid_cancel_rollback` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `esp_ota_set_boot_partition` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `esp_ota_write` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `esp_partition_erase_range` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `esp_partition_read` | flash read |
| `esp_random` | return 2: random numbers for the session token of the login page (`h_login`); reads the hardware random number register (`esp_hw_support/hw_random.c`), does not touch pins |
| `esp_read_mac` | C library / other, does not touch pins |
| `esp_register_shutdown_handler` | **restart** — §2 |
| `esp_reset_reason` | C library / other, does not touch pins |
| `esp_restart` | **restart** — §2 |
| `esp_rom_crc32_le` | C library / other, does not touch pins |
| `esp_rom_delay_us` | time, log |
| `esp_rom_gpio_connect_in_signal` | **pins** — §2, §3 |
| `esp_rom_gpio_connect_out_signal` | **pins** — §2, §3 |
| `esp_sleep_enable_ext1_wakeup_io` | **pins** during sleep — §2 |
| `esp_task_wdt_add` | C library / other, does not touch pins |
| `esp_task_wdt_reset` | C library / other, does not touch pins |
| `esp_test_clr_hw_statistics` | network |
| `esp_timer_create` | time, log |
| `esp_timer_get_time` | time, log |
| `esp_timer_start_once` | time, log |
| `esp_timer_start_periodic` | time, log |
| `esp_timer_stop` | time, log |
| `esp_wifi_ap_get_sta_list` | network |
| `esp_wifi_clr_tx_statistics` | network |
| `esp_wifi_connect` | network |
| `esp_wifi_disconnect` | network |
| `esp_wifi_enable_tx_statistics` | network |
| `esp_wifi_get_band_mode` | network |
| `esp_wifi_get_bandwidths` | network |
| `esp_wifi_get_config` | network |
| `esp_wifi_get_protocols` | network |
| `esp_wifi_get_ps` | network |
| `esp_wifi_get_tsf_time` | network |
| `esp_wifi_get_tx_statistics` | network |
| `esp_wifi_init` | network |
| `esp_wifi_clear_ap_list` | network; first setup in one pass (Ч-049 §7): frees the driver's list of found networks after a stopped search (`scan_watch`); Wi-Fi driver only, no pin |
| `esp_wifi_scan_get_ap_records` | network |
| `esp_wifi_scan_start` | network |
| `esp_wifi_scan_stop` | network; first setup in one pass (Ч-049 §7): stops a search of the first-setup page that runs past its time limit or meets a protected operation (`scan_watch`); Wi-Fi driver only, no pin |
| `esp_wifi_set_band_mode` | network |
| `esp_wifi_set_bandwidths` | network |
| `esp_wifi_set_config` | network |
| `esp_wifi_set_mode` | network |
| `esp_wifi_set_protocols` | network |
| `esp_wifi_set_ps` | network |
| `esp_wifi_set_storage` | network |
| `esp_wifi_sta_get_ap_info` | network |
| `esp_wifi_sta_get_negotiated_phymode` | network |
| `esp_wifi_start` | network |
| `esp_wifi_stop` | network |
| `fcntl` | C library / other, does not touch pins |
| `free` | memory |
| `g_wifi_default_wpa_crypto_funcs` | network |
| `g_wifi_osi_funcs` | network |
| `gpio_config` | **pins** — §2, §3 |
| `gpio_get_level` | **pins** — §2 (except reads: `gpio_get_level`, `rtc_gpio_is_valid_gpio`) |
| `gpio_hold_dis` | **pins** — §2, §3 |
| `gpio_install_isr_service` | **pins** — §2, §3 |
| `gpio_isr_handler_add` | **pins** — §2, §3 |
| `gpio_reset_pin` | **pins** — §2, §3 |
| `gpio_set_direction` | **pins** — §2, §3 |
| `gpio_set_intr_type` | **pins** — §2, §3 |
| `gpio_set_level` | **pins** — §2, §3 |
| `gpio_set_pull_mode` | **pins** — §2, §3 |
| `heap_caps_aligned_alloc` | memory |
| `heap_caps_calloc` | memory |
| `heap_caps_free` | memory |
| `heap_caps_get_free_size` | memory |
| `heap_caps_get_largest_free_block` | memory |
| `heap_caps_get_minimum_free_size` | memory |
| `heap_caps_malloc` | memory |
| `httpd_query_key_value` | HTTP server |
| `httpd_register_uri_handler` | HTTP server |
| `httpd_req_get_hdr_value_str` | HTTP server |
| `httpd_req_get_url_query_str` | HTTP server |
| `httpd_req_recv` | HTTP server |
| `httpd_req_to_sockfd` | HTTP server |
| `httpd_resp_send` | HTTP server |
| `httpd_resp_send_chunk` | HTTP server |
| `httpd_resp_send_err` | HTTP server |
| `httpd_resp_set_hdr` | HTTP server |
| `httpd_resp_set_status` | HTTP server |
| `httpd_resp_set_type` | HTTP server |
| `httpd_sess_trigger_close` | HTTP server |
| `httpd_start` | HTTP server |
| `ipaddr_addr` | network |
| `ledc_channel_config` | fan **pin** (7) — §2 |
| `ledc_stop` | fan **pin** (7) — §2 |
| `ledc_timer_config` | fan **pin** (7) — §2 |
| `lwip_accept` | network |
| `lwip_bind` | network |
| `lwip_connect` | network |
| `lwip_listen` | network |
| `lwip_recv` | network |
| `lwip_send` | network |
| `lwip_sendto` | network |
| `lwip_setsockopt` | network |
| `lwip_shutdown` | network |
| `lwip_socket` | network |
| `malloc` | memory |
| `mdns_delegate_hostname_add` | network; return 2: the module's own mDNS name `dpos-esp-xxxx` next to `dpos-esp` (`mdns_own_update`) |
| `mdns_delegate_hostname_set_address` | network; return 2: the address of the module's own mDNS name follows the address of the module (`mdns_own_update`) |
| `mdns_hostname_set` | network |
| `mdns_init` | network |
| `mdns_service_add` | network |
| `memchr` | C library / other, does not touch pins |
| `memcmp` | C library / other, does not touch pins |
| `memcpy` | C library / other, does not touch pins |
| `memset` | C library / other, does not touch pins |
| `nvs_close` | flash read |
| `nvs_commit` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `nvs_erase_all` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `nvs_erase_key` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `nvs_flash_erase` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `nvs_flash_init` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `nvs_get_i32` | flash read |
| `nvs_get_str` | flash read |
| `nvs_get_u8` | flash read |
| `nvs_open` | flash read |
| `nvs_set_i32` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `nvs_set_str` | module flash write — only under `flash_wr_take` (Lin-6, MISO window; M0-A §2a) |
| `pcTaskGetName` | FreeRTOS |
| `rtc_gpio_deinit` | **pins** — §2, §3 |
| `rtc_gpio_force_hold_dis_all` | **pins** — §2, §3 |
| `rtc_gpio_hold_dis` | **pins** — §2, §3 |
| `rtc_gpio_is_valid_gpio` | **pins** — §2 (except reads: `gpio_get_level`, `rtc_gpio_is_valid_gpio`) |
| `rtc_gpio_isolate` | **pins** — §2, §3 |
| `snprintf` | C library / other, does not touch pins |
| `spi_periph_signal` | **pins** (SPI driver with pins −1; signal numbers) — §2 |
| `spi_slave_free` | **pins** (SPI driver with pins −1; signal numbers) — §2 |
| `spi_slave_get_trans_result` | **pins** (SPI driver with pins −1; signal numbers) — §2 |
| `spi_slave_initialize` | **pins** (SPI driver with pins −1; signal numbers) — §2 |
| `spi_slave_queue_reset` | **pins** (SPI driver with pins −1; signal numbers) — §2 |
| `spi_slave_queue_trans` | **pins** (SPI driver with pins −1; signal numbers) — §2 |
| `sprintf` | C library / other, does not touch pins |
| `strchr` | C library / other, does not touch pins (return 2: `setup_cookie_get`) |
| `strcmp` | C library / other, does not touch pins |
| `strlcpy` | C library / other, does not touch pins |
| `strlen` | C library / other, does not touch pins |
| `strncmp` | C library / other, does not touch pins |
| `strnlen` | C library / other, does not touch pins (M1-B: access point password length) |
| `strtol` | C library / other, does not touch pins |
| `strtoul` | C library / other, does not touch pins |
| `temperature_sensor_enable` | chip temperature sensor |
| `temperature_sensor_get_celsius` | chip temperature sensor |
| `temperature_sensor_install` | chip temperature sensor |
| `uxTaskGetStackHighWaterMark` | FreeRTOS |
| `vPortEnterCritical` | FreeRTOS |
| `vPortExitCritical` | FreeRTOS |
| `vPortYield` | FreeRTOS |
| `vTaskDelay` | FreeRTOS |
| `vTaskDelete` | FreeRTOS |
| `vTaskSuspendAll` | FreeRTOS |
| `vsnprintf` | C library / other, does not touch pins |
| `xPortInIsrContext` | FreeRTOS |
| `xQueueCreateMutexStatic` | FreeRTOS |
| `xQueueGenericCreate` | FreeRTOS |
| `xQueueGenericReset` | FreeRTOS |
| `xQueueGenericSend` | FreeRTOS |
| `xQueueReceive` | FreeRTOS |
| `xQueueSemaphoreTake` | FreeRTOS |
| `xTaskCreatePinnedToCore` | FreeRTOS |
| `xTaskResumeAll` | FreeRTOS |
<!-- nmu:end -->

## 3e. `-Wl,--wrap` wrappers (M0-S, review of the M0 merge, pins S-1)

Frozen list (`main/CMakeLists.txt`; `check_lines.py WRAP_FROZEN` — the same): a new or missing `--wrap` line is a
refusal. In the ELF every symbol has a `__wrap_…`, and **all** references to the real symbol (call, jump, address load) come
only from the wrapper itself (and from inside the symbol itself). Checked on build 0.14.0: exception vector `jal __wrap_xt_unhandled_exception`,
`jal __wrap_panicHandler`, IDF crash path → `__wrap_esp_panic_handler`, `mspi_init` → `__wrap_esp_mspi_pin_init`; on a copy
without the three crash `--wrap` lines — refusal.

<!-- wrap:begin -->
| symbol | why |
|---|---|
| `esp_mspi_pin_init` | B-1: remove the TMS and CS pull-ups enabled by the chip reset, as the first application code |
| `esp_panic_handler` | Lin-3: release the lines before printing and writing the dump (0.13.5) |
| `panicHandler` | Lin-3: release the lines on entry to the crash interrupt from vectors.S (0.13.11) |
| `xt_unhandled_exception` | Lin-3: release the lines on entry to an exception from vectors.S (0.13.11) |
<!-- wrap:end -->

## 3f. What the static check does not catch (limitations)

- **Semantic edits at a place already in the list**: another pin number, level, mode or condition in an already listed call
  (`gpio_set_level(PIN_TDI, 1)` → `gpio_set_level(PIN_CS, 1)` in the same function, a removed RESET check before it) — the count and
  symbols are the same, the gate stays silent. This is caught **only by the line test** (`test/lines`, model rules at every step) and by review.
- A register address obtained without a cast and without a number in the text: through `memcpy` into a pointer variable, a union,
  data from flash/NVS/network, a pointer handed over by a library; a write through a pointer to a register structure obtained the same way.
  Partly — §3b (object: relocations and `lui` with peripheral bases), otherwise — the line test and review.
- Code outside the main component (IDF, ROM, bootloader) — only §2 from the IDF 5.5.6 source and §3d (which functions are called).
- Preemption and ordering in time (for example, the device going off inside `jtag_lines_take` between the RESET check and enabling
  the outputs) — not a subject of the static check; the line test sees preemption only at the points where model time advances.

## 4. Check against the rules S0 §3.2 / Lin-1…Lin-7 by the list

- Lin-1, Lin-2: there is no place where the lines to the device become outputs without a command: outputs are enabled only by
  `btn_press` and `btn_press_hold` (key; M1-A), `jtag_lines_take` (TCK/TMS/TDI), `h_reset` (RESET, open drain), `sl_window_open` (MISO, only
  by the SPI2 signal), all — on the commands from the table. Since M0.1 `sl_window_close` does not enable the output even for an instant (before 0.14.0 it did,
  by GPIO register level when the ROM function selected the GPIO signal, #71); the line test checks this with a model rule at every step. Startup — `pins_safe` as the first operation of `app_main` ✅ (test: the first IDF function in `app_main` on every start —
  `rtc_gpio_force_hold_dis_all`).
- Lin-3: reset — 100 ms; JTAG — ≤ 1.23 s per short operation, load — ≤ FL_MAX with abort on RESET; on a crash or
  watchdog — `pins_release_now` from the crash-entry wrappers; on `esp_restart` (restart, update, rollback;
  no restart for lack of a network since M1-B) — handler `pins_release_shutdown`; on sleep — JTAG free (`fl_busy_take`), key released ✅.
- Lin-3, M0.2: restart on frame 10 op 5 (#85) — the same path as `/api/reboot`: `upd_restart_task` (100 ms) → `restart_later`
  (500 ms, waits for the end of the configuration load) → `esp_restart` → `pins_release_shutdown` (all lines — inputs, key released, TMS pull-up removed);
  op 5 refuses (`BUSY_FPGA`) while a configuration load is running or the key is pressed, so op 5 never releases the key by a restart; a press
  that arrives after the reply is not released either since M1-A — `restart_later` waits for the key release (`key_pressed`, no limit). Test: `op5_restart`, `op5_key`, `op5_c4`,
  `op5_update`, `op5_http` — at the moment of the restart no line is driven, after the start — inputs.
- Lin-4 (M1-A, S3 2.14 §5.3, §5.4): two kinds of press. **Press for N ms** (`/api/button?ms=N`, the requester's command to switch the device on
  or off, safety rules items 13, 19) — timer `btn_timer_cb` ≤ 600 000 ms. **Hold** (`btn_press_hold`: C4 load —
  `fs_press_if_on`; direct PC path — `/api/button?hold=1`, only with RESET = 1 and IDCODE) — no deadline; released only by:
  rule 5.3 `key_rule_check` at the end of a load (`fs_task`, `h_fl_load`; IDCODE + SAMPLE with RESET = 1, pin 6 — output at
  level 1), the "release the key" command `btn_cmd_release` (frame 10 op 6, `/api/button/release`, `/api/button?ms=0`) and
  the watcher `btn_off_cb` (RESET = 0 for ≥ 5 s in a row; edges — RESET interrupt counter). The load watcher `fs_watch_cb`
  no longer releases the key (it only aborts JTAG). Restart (`restart_later`) and rollback (`monitor_task`)
  wait while the key is pressed (no restart for lack of a network since M1-B — C3); sleep — only after the watcher releases the hold (`!s_btn_hold`); a crash — `pins_release_now`
  releases the key (residual case S3 §5.7). Return 1 of M1-S: while the key is pressed "for N ms" no configuration load starts (`h_fl_load` — 409, frame 8 LOAD — `FS_E_BUSY`; otherwise
  its timer would release the key without rule 5.3 — scenarios `key_ms_load`, `key_ms_load_fail`); a rule 5.3 read with a RESET edge or
  a JTAG operation not issued between IDCODE and the end of SAMPLE is not counted (`key_rule_torn`); every JTAG operation is under the JTAG flag (`jtag_flag`,
  model rule at every step). Test: scenarios `key_*` (17), `c4_load`, `c4_off_mid`, `c4_key_nolimit`,
  `restart_btn`, `rollback`; on the 0.14.3 sources all 22 fail.
- First setup in one pass (S3 2.20 §9.5.2, change note Ч-049 §7): with the stored choice "no login" `auth_ok` asks nothing, so in `SET UP` every handler of this
  list is reached by anyone on the module's network — a project decision, named on the setup page. What still stands before the handlers: the route table of the state
  (nothing but the setup routes in `NEVER SET UP`, nothing in `LOCKED`); `req_local_ok` — a request with a foreign `Origin` or `Host` gets 403 before the login on every
  route (scenario `t8_open`: all 44 routes × foreign origin and foreign host — 403, no line driven, no key, no JTAG, no restart, storage untouched); port 5350 takes only a
  `DPOSAUTH` line. "No login" comes only from the stored key `espcfg/admin_none` = `yes`; an absent or unreadable key gives `NEVER SET UP` / `LOCKED` as before. The search
  for networks (`h_setup_scan`, `scan_collect`, `scan_watch`) calls Wi-Fi driver functions only, takes no lock of the SPI link or the flash, is not started during an FPGA
  load or a module update and is stopped by the supervisor when one starts (scenario `t8_scan`). Sleep: `monitor_task` and `sleep_now` are byte for byte those of 0.15.0;
  `net_step` and `app_main` move `s_stay_until_us` later (never earlier) — 10 min after a start that is not a wake-up for a module that is not set up or has no home
  network, and 60 s past a client on the access point, at most 30 min from the start (scenarios `t8_setup_awake`, `t8_setup_hold`, `t8_setup_leave`, `t8_setup_after`,
  `t8_setup_home`, `t8_setup_home_bad`). Return 2 (a trial on a bare board): login page with sessions
  (`h_login`, `h_logout`, `login_ok` — no pin, no task, no restart; with a session or the password the same handlers are reached as with the `Basic` header before); the
  module's own mDNS name (`mdns_own_update`: two mdns functions); 10 min before sleep after power-up and on the start after the first setup — `app_main` sets
  `s_stay_until_us` once, `monitor_task` and `sleep_now` unchanged; while awake with the instrument off the rules of the lines are those of every awake module (scenarios
  `boot_off`, `t8_bench_power`: no line driven, pull-ups off). §3c: `(outside a function)` `asm` 4 → 6 (`login.html`), the `auth_load` cast gone — allowed places 72 → 73.
  §3d: + `_binary_login_html_start`, `_binary_login_html_end`, `esp_random`, `mdns_delegate_hostname_add`, `mdns_delegate_hostname_set_address`, `strchr`;
  − `mbedtls_base64_encode` — 236 → 241. Return 1 after the review: `h_stay` and `net_step` write
  `s_stay_until_us` inside a critical section; `h_index` and `h_setup_page` add the header `X-Frame-Options` (`httpd_resp_set_hdr` — already in §3d); frame 11 `op` 4 outside
  `SET UP` no longer takes `ap_none` alone for an access-point choice; no place, no symbol, no count changed. A request without `Origin` from a foreign page still reaches the
  `GET` routes of a module without a login; of the places of this list that is `h_fl_status` → the JTAG status read (65 TCK edges under the load flag; the handler is unchanged) — named in S3 §9.5.2. The six sleep scenarios of 0.15.0 (`boot_off`, `sleep_wake`, `boot_residual`, `sleep_btn`, `key_sleep_hold`, `key_sleep_glitch`)
  now start with a home network in the model storage — a fitted module, for which nothing changed.
- T8 (start-up states, S3 2.18 §9.5.1): the state is decided once in `app_main` (`auth_start`, right after `nvs_flash_init`; the storage is never erased at start and a
  failure does not restart the module). The handlers that drive lines (`h_reset`, `h_button`, `h_button_release`, `h_idcode`, `h_jtag_read`, `h_fl_*`, `h_spi_start/stop`,
  `h_update`, `h_reboot`, `h_test_panic`) are registered only in `SET UP` (`web_start`: one of three tables) and each still begins with `auth_ok`, which refuses in every other
  state whatever the header says (`s_auth_set`); port 5350 (`sl_tcp_task`) is created only in `SET UP` — the single changed condition in `sl_start_locked`. In `NEVER SET UP`
  the only request that leads to a place of this list is `POST /api/setup` → `restart_later` (one task per start, after both NVS writes); in `LOCKED` — none. The channel
  from the processor (frames 1–11: `sl_frame`, `fs_*`, key rule 5.3, restart by frame 10) is the same in every state. Functions of the §6 list of the T8 specification
  (`pins_safe`, `pins_release_shutdown`, crash wrappers, `btn_*`, `key_*`, `jtag_*`, `sleep_now`, `restart_later`, `monitor_task`, `sl_window_open/close`, `sl_lines_quiet`,
  `sl_frame`) and the files `pins.h`, `lines.c`, `fpgaload.c`, `fpgaspi.c`, `key_logic.*`, `fan_logic.*`, `net_logic.*`, `upd_logic.*`, `wtest.c` are byte for byte those of 0.15.0.
  Returns 1 and 2 of A2 (one admin password in force for both logins until the restart; one more try with WPA2 for the setup network; refusals between a write
  and the restart; the body of a password request received before the flash-request flag; a `LOCKED` trial firmware not confirmed by frame 10; `LOCKED` on a
  read error) added no place and no external symbol (`setsockopt`, `httpd_req_to_sockfd`, `esp_timer_get_time` were in the list); the restart after the first
  setup is now started in `h_setup_post` (the wrapper `flash_req_wrap` and `h_setup_post_body` are gone, one allowed pattern fewer). Test: scenarios `t8_*` (33): in `NEVER SET UP` and `LOCKED` (also without storage) each of the 43 routes of 0.15.0 answers 404 (`GET /` in `NEVER SET UP` — the setup page),
  port 5350 is not opened, and after them no output episode, key press, JTAG operation, RESET pulse or restart is counted and `DLN1` shows no output; frames 7, 8, 10 give the
  results of `c4_load`, `key_rule_nohold`, `op5_restart` in both states; in `SET UP` every route answers 401 without the right login.
- Lin-6: CS, CLK, MOSI, TDO, SDA, SCL — not a single place with an output or a pull; `gpio_config` in `pins_safe` and
  `sl_lines_quiet` — inputs without pulls; pins are not given to the SPI driver ✅. The MISO window ≤ 20 ms holds during a flash write too:
  the write (`flash_wr_take`) waits for the window to close, the window (`sl_window_open`) does not open while a write is running (M0-A, review of M0).
- Lin-7: JTAG is not driven with RESET = 0 (`jtag_lines_take`, M0-A); if RESET drops in the middle of an operation the TCK/TMS/TDI outputs
  are disabled by the RESET interrupt itself (`ln_reset_isr`, IRAM, M0-S per M-1), the flag `s_ln_jtag_abort` aborts the operation
  (`jtag_read_op` — 256-bit step, `jtag_read_dr`, `fl_off` → `fl_shift`/`fl_poll`/`fl_load`); MISO — `sl_window_open` checks RESET
  at the start and again under the interrupt lock before enabling the output, an open window at RESET = 0 is closed by the RESET interrupt
  itself (`ln_reset_isr`, M0.1 #80; previously — a timer after ≈ 20 ms); since 0.14.2 (M0.1-B, review of M0.1 R-1) the interrupt counts RESET
  edges and with the window open releases MISO on **any** edge without checking the level, and enabling the output compares the edge counter with
  the snapshot taken when the slave buffer was armed (`post_setup_cb`, before the first bit of the frame) — a short RESET pulse (0 → 1) at any moment
  from arming the buffer to enabling the output cancels or closes the window (test `miso_reset_pulse`: (a) a pulse at every pin change of the
  open sequence, (b) a pulse with the window open and a delayed interrupt, (c) a pulse during frame parsing, (d) a pulse between the end of the
  transfer and the task taking the result — #84; independent scenarios `rv_*` R1–R7); if the GPIO interrupt service did not install
  (`watch_ok` = false), the window never opens (review B2-2, `rv_noisr_off`, `rv_noisr_pulse`); reading RESET under the lock catches
  a falling edge the interrupt has not counted yet (`miso_off_irq_late`, mutation "without the RESET read", review B2-1); since 0.14.3 (M0.2, #89,
  #106) the window does not open for a frame older than 1 000 ms from the end of its transfer — the loader (S8 §5.3.3 item 4) considers the line free
  3 025 ms after the last transfer, the window is closed no later than 1 020 ms (tests `miso_late`, `miso_c7_single`, `miso_c7_queue`,
  `miso_c7_queue2`, `miso_queue_age`; model rule "S-7" in all scenarios); interrupt type "any edge", the status bit latches (TRM
  ESP32-C5 v1.1, reg. 8.11 `GPIO_STATUS_REG` R/W/WTC, reg. 8.15 `GPIO_PINn_INT_TYPE` = 3; IDF `gpio.c:166-167, 489-499`);
  the shortest pulse the edge detector catches is not given in the documentation ❓; a pull-up
  exists only on TMS (`ln_tms_pull_rule`), in all other places it is disabled: `pins_safe` (FLOATING), `jtag_lines_take`
  (FLOATING after `gpio_reset_pin`), `pins_release_now` (M0-A) ✅.

Mismatches between the list and the code: **0** (return 2 of "first setup in one pass", `check_lines.py` on build 0.16.0: source 289 places / 188 rows, object 160 references (4 objects), allowed forbidden places 73, external symbols 241, ELF — in place).
Revision "first setup in one pass" and its return 1: **0** (allowed forbidden places 72, external symbols 236). Differences from revision T8, each explained: external symbols 234 → 236 — `esp_wifi_scan_stop`, `esp_wifi_clear_ap_list`; nothing else.
Revision T8: **0** (source 289 places / 188 rows, object 160 references (4 objects), allowed forbidden places 72, external symbols 234). Differences from build 0.15.0, each explained: source +1 place / +1 row and object +1 reference — `h_setup_post` → `restart_later`; objects 3 → 4 — `auth_logic.c.obj`, no reference to pins in it; allowed forbidden places 67 → 72 — the five of the revision paragraph; external symbols 232 → 234 — the two `setup.html` symbols.
Revision M1-S: **0** (`check_lines.py` on build 0.15.0: source 288 places / 187 rows, object 159 references, allowed forbidden places 67, external symbols 232 (no new ones), ELF — in place; output — `mcpscope/ref/m1/check_lines.txt`).
Revision M1-A (branch, number 0.14.3): **0** (source 289 places / 188 rows, object 160 references, allowed forbidden places 63, external symbols 233).
Revision M1-B (branch, number 0.14.3): **0** (source 273 places / 172 rows, object 145 references, allowed forbidden places 67, external symbols 232).
Revision M0.2: **0** (`check_lines.py` on build 0.14.3: source 274 places / 173 rows, object
146 references, allowed forbidden places 63, external symbols 233 (no new ones), ELF — in place).
Earlier revisions: **0** (revision M0.1-B, build 0.14.2: source 272 places / 171 rows, object 144 references, allowed forbidden
places 63, external symbols 233); **0** (revision M0.1, build 0.14.1: source 272 / 171, object 144, allowed forbidden places 64, external
symbols 233 — entry of M0.1-A, review of M0.1 §1); **0** (revision M0-S, build 0.14.0: source 268 places / 168 rows, object
143 references, allowed forbidden places 58, external symbols 233, ELF — in place;
before M0.1-B this said "21" — an outdated number, review of M0.1 R-3). Check of the tool by insertions (M0-S, repeated
review of M0-A S-1): `REG_WRITE(DR_REG_GPIO_BASE + 0x38, …)`, `((volatile uint32_t *)&IO_MUX)[PIN_CS] |= BIT(8)`, inline-asm `sw`
to a computed address, `*(uint32_t *)(0x60091000u | 0x38u)`, a macro, a function pointer, a second call in a function,
`gpio_ll_pullup_en`, a new IDF function without a pin name (`esp_wifi_set_max_tx_power` — caught only by §3d), `gpio_hold_en` —
**refusal on each of the 10**; for build 0.15.0 — refusal on 12 of 12 insertions (`mcpscope/ref/m1/check_lines_insertions.txt`). Revision M0-A: a macro in
`#define`, a pointer to `gpio_set_direction`, a write `*(volatile uint32_t *)GPIO_ENABLE_W1TS_REG`, a write through
`gpio_dev_t *d`, a new call — refusal on each.
