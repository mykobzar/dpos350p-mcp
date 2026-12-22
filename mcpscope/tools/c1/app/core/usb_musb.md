# USB device on the V3s MUSB without the firmware (`usb_musb.c/.h`, 2026-11-08)

Status: **builds** as part of `fw/build.sh` (`-O2 -Werror`, ARM GCC 14.2; external symbols only `time_us`, `time_ticks`, `delay_us`, `dcache_clean`).
Review fixes (`usb_musb_review.md`, items 1–18) are applied, §10.
**Checked on the device 2026-11-08 ✅** (`tools/usb_first_test.py`, `tools/usb_dbg.py`, `tools/usb_mode.py`): with the stock FADDR order (before the status stage) the host **does not accept the address** (`usb_dbg` log: SET_ADDRESS → silence → reset, twice); with `USB_INIT_LATE_FADDR` (as Linux) — enumeration in 0.5 s, High Speed. This is now the default (`app_usb_flags`; flags can be passed as 4 bytes after `USB_MODE`). Counter stream: **DPB 47.52–47.56 MB/s**, 0 errors (475 MB / 10 s, 950 MB / 20 s); AUTOSET (0x11) and SPLIT m=2 (0x05) — the same 47.56; **DMA (0x09) — the USB controller's built-in DMA: 47.2 MB/s without errors (= PIO, the bus limit), chunks up to 255.5 KB (60 s, 2.81 GB, 46.8 MB/s, a 5.56 ms chunk without the CPU).** It is not in the V3s datasheet; it was found in the Allwinner linux-3.4 BSP (`allwinner-zh/linux-3.4-sunxi`, `drivers/usb/sunxi_usb`: `udc/sunxi_udc_config.h` — `SW_UDC_DMA_INNER` for `CONFIG_ARCH_SUN8IW8` = V3s; `udc/sunxi_udc_dma.c` `sunxi_dma_set_config`; `include/sunxi_usb_bsp.h` `USBC_REG_o_DMA_*`; copies in `dpos350p/dl/usb_dma_bsp/`). Registers from `0x01C19000`: `0x500` enable, `0x504` status (write 1 — clear), channel n: `0x540+0x10n` configuration (26:16 packet size, bit 4 direction 0 = TX, 3:0 EP, bit 31 start), `+4` address, `+8` length (read — remainder). **Length is 18 bits** (measured: 0x80000 and 0x100000 — nothing, 0xFFE00 → 0x3FE00) → chunk ≤ 0x3FE00. Endpoint setup as for the system DMA (AUTOSET|MODE|DMAENAB|DMAMODE), `BUS_SEL` = 1.
- System DMA (0x89, bit `USB_OPT_SYSDMA`): 38.6–38.9 MB/s — the limit of FIFO writes over AHB (chunk trace: DMA does not wait for the host). Found during analysis: `DATA_BLK_SIZE` (DS 4.8.4.12) 0 = 32 B and wait 8 (Linux) give 26 MB/s; block 128 + receiver burst 16 — 38.9; a block that does not divide 512 corrupts the stream; wait 0 hangs the channel.
- Fixed: a tail left in the FIFO after DMA stops in the middle of a packet (FlushFIFO acts only on an armed packet) → PIO packet > 512 B, -EOVERFLOW.
- A simultaneous large stream over USB and Wi-Fi is not planned; with frequent Wi-Fi requests the USB stream drops (`esp_poll` holds the loop) — deferred. With an open Wi-Fi session the stream from the CPU drops to 39.5 MB/s — the CPU shares time with the ESP channel. After STOP in DMA mode the STAT reply sometimes gives "Value too large" (remainder of the stream in the FIFO) ❓.

Before the test: everything below marked 🟡/❓ is checked by the very first run.

Marks: ✅ taken from code that works on this device, or from sources/datasheet · 🟡 by analogy (Linux/U-Boot/TinyUSB) · ❓ experiment.

## 1. What it is
- Polling without interrupts: `usb_init(flags)` **only on explicit request** (the D+ pull-up interferes with QC charging, `docs/39`), then
  `usb_poll()` from the main loop. `usb_deinit()` (= `usb_off`) — disconnect from the bus and power the block down, like the firmware's `usb_device_exit`.
- Signatures match the core hooks (`hw.h`: `usb_init(u32)`, `usb_poll()`, `usb_deinit()`; weak stubs in `hooks.c`).
- Descriptors: VID:PID `8888:2222`, bcdUSB 2.00, EP0 64 B, one configuration, interface 0 of class `0xFF`, bulk IN `0x81`,
  bulk OUT `0x01`, 512 B (HS) / 64 B (FS); device qualifier and other-speed config present. Strings: 1 `FNIRSI`, 2 `DPOS350P bare`,
  3 serial (`usb_set_serial()`, default `BARE0001`; the flash UID/SID can be supplied by the app).
- EP0: GET_DESCRIPTOR (1, 2, 3, 6, 7; with `USB_INIT_FS_ONLY` 6/7 — STALL), SET_ADDRESS (FADDR is written **before** `CSR0 = 0x48`, as in the firmware; the old "after status" way — `USB_INIT_LATE_FADDR`), SET/GET_CONFIGURATION, GET_STATUS,
  CLEAR/SET_FEATURE (ENDPOINT_HALT only for 0x00/0x80/0x01/0x81, remote wakeup — accepted and ignored), GET/SET_INTERFACE (alt 0). Everything else — STALL. An IN request with wLength = 0 has no data stage.
- Enumeration does not depend on a slow main loop: while the device is not configured and the host is sending something, `usb_poll()` itself
  spins EP0 until 3 ms of silence (no more than 20 ms per call); without a host it returns at once.
- Bus reset → everything from scratch (FADDR 0, the stream stops with `stream_err = 1`, rings are cleared). MUSB sees cable removal as
  suspend (VBUS forced "present") — the stream stops with `stream_err = 1`; plugging in looks like reset → re-enumeration happens by itself.

## 2. Registers (base `0x01C19000`, sunxi layout, not standard MUSB)
| address | register | what we do | source |
|---|---|---|---|
| `+0x00+ep*4` | FIFO EP0…EP5 (one word per EP) | 32-bit writes/reads, tail in bytes | Linux `sunxi.c:385` ✅ |
| `+0x40` u8 | POWER | bit 5 HSEnab, 6 SoftConn, 7 ISOUpdate=0; bit 4 HSMode — speed | firmware FUN_4006c6a8/ad0c ✅ |
| `+0x41` | DEVCTL | read only (into the status) | — |
| `+0x42` | INDEX | EP select for 0x80…0x9F | ✅ |
| `+0x43` | VEND0 | 0 = PIO; `0x01` = DMA, DRQ on EP1 TX — only while a DMA chunk is running | firmware FUN_4006c264, TinyUSB `USBC_SelectBus` ✅/🟡 |
| `+0x44/46` u16 | INTRTX/INTRRX | flags, **cleared by writing 1** (W1C) | Linux `sunxi_musb_interrupt` ✅ |
| `+0x48/4A` | INTRTXE/RXE | EP0+EP1 TX, EP1 RX (as the firmware; the IRQ is not enabled in the GIC) | ✅ |
| `+0x4C` u8 | INTRUSB | W1C: 0 suspend, 1 resume, 2 reset, 5 discon | ✅ |
| `+0x50` | INTRUSBE | `0x07` (suspend, resume, reset; the firmware passes bit numbers 0/1/2/5 to FUN_4006c5ac, which does `orr` → result 0x07) | disassembly 0x4006c5ac ✅ |
| `+0x80` | TXMAXP | `mps | (m−1)<<11` | Linux `musb_gadget.c` 🟡 |
| `+0x82` | CSR0 / TXCSR | see §4 | `musb_regs.h` ✅ |
| `+0x84/86/88` | RXMAXP / RXCSR / RXCOUNT(COUNT0) | | ✅ |
| `+0x90/92` | TXFIFOSZ (u8: log2(size/8), bit 4 DPB) / TXFIFOADD (u16, address/8) | | plugin `mcp9-dpb` on the device ✅ |
| `+0x94/96` | RXFIFOSZ / RXFIFOADD | | ✅ |
| `+0x98` | FADDR (with INDEX=0) | | Linux ✅ |
| `+0x400` | ISCR | W1C bits 4–6 are never written with a one | U-Boot `USBC_WakeUp_ClearChangeDetect` ✅ |
| `+0x410` | PHYCTL | bit-serial write into the PHY | firmware/Linux ✅ |
| `+0x420` | OTGCTL | bit 0: PHY0 → MUSB | Linux `sun4i_usb_phy0_reroute` 🟡 |
| `0x01C1A810` | PMU0 HCI_PHY_CTL, bit 1 SIDDQ | only with a flag | Linux `sun8i_v3s_cfg` 🟡 |
| CCU `0x01C200CC` | USBPHY_CFG: bit 8 PHY0 sclk, bit 0 PHY0 reset | `|= 0x101` | firmware FUN_4006c384 ✅ |
| CCU `0x60` / `0x2C0` | BUS_CLK_GATING0 / BUS_SOFT_RST0, bit 24 OTG, bit 6 DMA | | ✅ |
| `0x01C00004` | SRAMC: bits 1:0 = 01 ("USB FIFO 8 KB mode") | as the firmware and U-Boot | FUN_4006c368 ✅ |

FIFO RAM layout: EP0 `0..63` (fixed), **EP1 RX `64..575` (never moves)**, EP1 TX from `576`: 512 / 2×512 / m×512 …
Limit — `usb_set_fifo_ram()` (default 4096; if the probe shows 8 KB — set 8192).

## 3. `usb_init(flags)` sequence
1. Clean start: reset OTG and PHY0 → `USBPHY_CFG |= 0x101`, gate and release reset of bit 24 (firmware order). Check that the registers
   respond (INDEX writes/reads back), otherwise `-1` and everything off (20 ms timeout).
2. SRAMC `0x01C00004` bits 1:0 = 01.
3. (flag `USB_INIT_FIFO_PROBE`) FIFO RAM probe by the CPU, §6; ends with a core reset.
4. PHY as the firmware's `FUN_4006ac68`: `PHYCTL=2` → three bit-serial writes → SRAMC → ISCR `|= 0x10C00` (DP/DM pull-up + VBUS_VALID_SRC=11),
   `|= 0x20000` (ID pull-up), FORCE_ID=11 (device), FORCE_VBUS=11 → `VEND0=0` → `PHYCTL=0`. Then OTGCTL bit 0 (unless
   `USB_INIT_NO_ROUTE`; the previous value is kept in the status as `otgctl_before`).
   - **Important:** in the firmware the bit-serial write function (FUN_4006c2b8) **does not use its address argument** (disassembly: `r0` is immediately
     overwritten with the PHYCTL address) — the bits go to PHY address 0, and the RES45/amplitude/threshold settings are in fact not applied. By default
     we repeat this **exactly** (that is how the device works at HS — 11 MB/s with the plugin). `USB_INIT_PHY_LINUX` — the correct writes per Linux
     (0x0C=1, 0x20=0x14 (5 bits), 0x2A=3 (2 bits)); `USB_INIT_PHY_NONE` — no writes.
5. Controller as `sunxi_udc_disable` + `sunxi_udc_enable`: masks 0, W1C flags, POWER: ISOUpdate=0, HSEnab=1 (or 0 with
   `USB_INIT_FS_ONLY`), INTRUSBE=0x07, INTRTXE=1, FADDR=0 → **SoftConn=1** (from this moment the host sees us).

`usb_deinit()`: stop DMA, VEND0=0, masks 0, flags cleared, **SoftConn=0**, 1 ms, then `USBPHY_CFG &= ~0x101`, OTG gate off,
OTG reset — exactly the firmware's `usb_device_exit` (FUN_4006b728 → FUN_4006ad84, FUN_4006c3d4) and `usb_quiesce()` from `power.c`.

## 4. Data transfer
- TX: "may load" ⇔ `TXCSR.TxPktRdy == 0` (for both single and double buffering — this is how `mcp9-dpb` works ✅).
  Commit — write the constant `cfg | WZC | TxPktRdy` (WZC = INCOMPTX|SENTSTALL|UNDERRUN|FIFONOTEMPTY are written as ones, Linux).
- FlushFIFO only when the FIFO is not empty (Linux `musb_gadget_enable`; MUSB: flushing an empty FIFO may corrupt data).
- RX: on `RxPktRdy` read `RXCOUNT` bytes, acknowledge `RXCSR` with WZC. If the receive ring (4 KB) is full, a packet > 16 B stays in the FIFO,
  and the host gets NAK until the app takes it with `usb_rx()`. A short one (≤ 16 B) has to be read to find out whether it is a command:
  if it is not a command and there is no room, it is kept in a separate slot and all following packets get NAK until the slot moves into the ring. No losses.
- `usb_tx()` → 16 KB ring; sent when there is no stream, in pieces of up to `unit` bytes; a short tail goes at once.
  `usb_tx_flush()` — ZLP after the data if the last packet was full.
- ZLP at the end of a stream (STOP / `total` exhausted) — if the last packet was full.

## 5. Speed-ups (switched on the fly: `usb_set_opts()` or the `MODE` command)
(The A/B switches of the v2 stream job queue are not here but in `usb_tune_set()` / STREAM_STAT TUNE, end of §13.)
| bit | option | what it does | confidence |
|---|---|---|---|
| 0 `DPB` (default) | (a) double buffer | TXFIFOSZ bit 4, 2×(m×512) | ✅ on the device with the plugin |
| 1 `LDM` | (b) burst FIFO writes | `ldmia r!,{r2-r9}` from RAM + 8 `str` to one FIFO address. STM into the FIFO is impossible: address +4 is the EP2 FIFO | 🟡 gain unknown |
| 2 `SPLIT` | (c) bulk split | `TXMAXP = 512 | (m−1)<<11`, FIFO ≥ m×512, load m×512 and **one** TxPktRdy; the core cuts it into 512 packets. m=1…8 (2nd argument of `MODE`), trimmed to `fifo_ram` | ❓ Linux assumes it exists (CONFIGDATA faked as `0xde`); if not, the host gets "babble" (packet > 512, error `-EOVERFLOW`) |
| 3 `DMA` | (d) system DMA | channel `USB_DMA_CH`=7, DRQ 17, source SDRAM linear, destination FIFO1 in IO mode, 32 bit, burst 1/8 (bit 6), `para=8`; TXCSR = AUTOSET|DMAENAB|DMAMODE (mode 1), VEND0=0x01. Two 16 KB buffers: while DMA sends one, the CPU fills the other. Tail < unit — PIO | ❓ "Allwinner never managed to get it to work" (Linux f301fe22) |
| 4 `AUTOSET` | TxPktRdy set by hardware | after a full load TxPktRdy is not written. Single buffer: if TxPktRdy = 0 after 1 µs — set it ourselves, `autoset_miss++`. Double: the state is ambiguous, we do **not** set it ourselves (otherwise a ZLP is possible in mid-stream), only count; a miss shows as counter errors on the PC. Measure `0x10` first, then `0x11` | ❓ |
| 5 `SRC_BUF` | stream source in RAM | `pattern_fill()` into a buffer, then a copy (plain or LDM). Without the bit the counter is written into the FIFO straight from registers (the fastest path) | ✅ code |
| 6 `DMA_BURST8` | DMA burst 8 | | ❓ |

DMA cannot hang the loop: `usb_poll()` only looks at registers. End of a chunk — the channel is not busy (`DMA_STA`) and either the queue end bit
(`DMA_IRQ_EN` bit `4·ch+2` is enabled, the GIC line is off), or `BCNT_LEFT = 0` after the channel was seen running / after 1 ms.
`VEND0 = 1` is set only for the duration of a chunk; if a SETUP or an OUT packet arrives meanwhile, the channel is paused, `VEND0 = 0`,
EP0/RX are served by the CPU, then everything is restored (in case BUS_SEL gives the FIFO bus to DMA ❓).
If `BCNT_LEFT` does not change for 50 ms **while the FIFO is free** (TxPktRdy=0) — pause + channel off, the stream stops with
`stream_err=2`, `dma_timeouts++`. If the FIFO is full (the host is not reading) it is not a failure, the timer does not run. `STOP` with DMA acts at once.
After any DMA stop in the middle of a chunk the EP1 FIFO is marked "dirty" and, as soon as EP1 is free, it is cleared with FLUSHFIFO
(unarmed bytes from DMA). After `dma_timeouts > 0` it is safer to do `usb_deinit()` + `usb_init()` before the next measurement. The DMA gate/reset is only switched on, never reset
(DMA may be used by the SPI path — **it needs another channel, not 7**).

Poll budget: `usb_poll()` feeds the stream for no longer than `poll_budget` µs (default 1000; 0 — one pass "until full"; more than
30 000 is not accepted — it is trimmed, and `MODE` also does `bad_cmds++`). Together with the enumeration loop (only while unconfigured) a call is ≤ 50 ms.

## 6. FIFO RAM size (4 KB per the datasheet or 8 KB per Linux)
- **CPU probe** (`USB_INIT_FIFO_PROBE`, before PHY and SoftConn): EP1 TX FIFO at address `lo` ← `0xA1000000|i`, EP2 TX at `hi` ←
  `0xB2000000|i`, then read RX FIFO EP3 at `lo` and EP4 at `hi` (fresh pointers after a core reset). Pass 0 (`hi=lo+1K`) checks
  that the method works at all. Code in `fifo_probe`: 1 — reading the RX FIFO without a packet does not return RAM (method unusable), 2 — 4 KB (address+4K
  wraps), 3 — 4 KB (empty above), 4 — 8 KB (wraps at 8K), 5 — 8 KB (empty above), 6 — ≥16 KB. First words — `fifo_probe_raw`. ❓
- **PC probe** (`FPRB off1 off2`, stream stopped): EP1 TX FIFO is placed at `off1` and filled with `0xAA000000|i`, the EP2 FIFO (not armed) —
  at `off2` with `0xBB000000|i`, then EP1 sends 512 B. A reply of all `AA…` — `off2` did not overlap `off1`; all `BB…` — the same
  RAM (wrap-around). Example: `FPRB 0x1240 0x0240` (4K+576 and 576) — `BB` ⇒ 4 KB. After the reply the EP1 layout is restored automatically.
  Accepted only at HS and with `576 ≤ off`, `off + 512 ≤ 2·fifo_ram`. `usb_set_fifo_ram()` accepts only 4096 or 8192.
  Unexpected data (neither AA nor BB) — there is no memory at `off1`.

## 7. Commands on OUT (packet of 4…16 bytes, the first 4 bytes are an ASCII code, the rest u32 LE)
| code | arguments | action |
|---|---|---|
| `STRT` | [total_lo] [total_hi] | stream from zero; 0/none — endless |
| `STOP` | — | stop at once (also with DMA); ZLP if the last packet was full. A `STRT` right after waits until the ZLP has gone |
| `STAT` | — | 144 B reply (`struct usb_stat_reply`, first word `'STAT'`) — **after** the stream ends |
| `MODE` | opts [m] [poll_budget_us ≤ 30000] | options §5; refused while a stream is running (`bad_cmds++`); FIFO re-layout when EP1 TX is empty |
| `FPRB` | off1 off2 (multiples of 8) | §6 |
| `RSET` | — | reset the statistics |
Other packets (and all > 16 B) are data for `usb_rx()`. `usb_cmd_enable(0)` switches command parsing off.

`STAT` reply (u32): magic, version, opts, flags (`m | hs<<8 | configured<<9 | streaming<<10 | stream_err<<12`), bytes lo/hi,
units (FIFO loads), busy_polls (how many times TX was busy — "how long we waited for the host"), ticks lo/hi (24 MHz, first→last
load), dma_chunks, dma_timeouts, bus_resets, suspends, setups, ep0_stalls, rx_packets, rx_bytes, cmds, bad_cmds, fifo_ram,
fifo_probe, txfifo (`TXFIFOSZ | TXFIFOADD<<8`), ISCR, OTGCTL before the write, DEVCTL, POWER, tx_ring_bytes, total lo/hi, rx_nak_full,
poll_budget, autoset_miss, fifo_probe_raw[0..2].

## 8. How to measure (order)
1. App: `usb_init(0)` on a touch/button, `usb_poll()` in the loop, on screen — `usb_get_stats()` (hs, configured, resets).
   On the PC: `lsusb -v -d 8888:2222` — descriptors, `bcdUSB 2.00`, speed 480M (`lsusb -t`).
2. Baseline: `MODE 1` (DPB), `STRT 0x40000000` (1 GiB), the PC reads and checks the counter (`host/bench`), then `STAT`.
   Device speed = bytes / (ticks/24e6); the PC measures its own.
3. One at a time: `MODE 0` (no DPB), `MODE 0x21`/`0x23` (buffer, plain/LDM), `MODE 0x11` (AUTOSET), `MODE 5 2`, `MODE 5 4` (split m=2/4;
   with DPB at 4 KB m is trimmed to 2), `MODE 0x09` (DMA), `MODE 0x49` (DMA burst 8). For each — a run + `STAT`, watch for
   counter errors on the PC, `autoset_miss`, `dma_timeouts`.
4. FIFO RAM: `usb_init(USB_INIT_FIFO_PROBE)` → `fifo_probe`; and/or `FPRB 0x1240 0x0240`; with 8 KB — `usb_set_fifo_ram(8192)` and split m=4 with DPB.
5. If HS does not come up / line errors: `USB_INIT_PHY_LINUX`; if there is no enumeration at all — `USB_INIT_NO_ROUTE` (as the firmware).

## 9. Risks and open points
- SET_ADDRESS following the firmware (FADDR before the status stage, with its `delay_ms(1)`): works on this device in the old firmware ✅.
  If the address is not accepted — `USB_INIT_LATE_FADDR`.
- ❓ OTGCTL bit 0: the firmware does not write it and still works — so after reset it is already MUSB (or the bit affects nothing). The write is harmless per
  Linux; `otgctl_before` in the status shows the original value.
- ❓ PMU SIDDQ (`0x01C1A810`) — the EHCI block, its bus may be unclocked; not touched by default.
- ❓ Options (b)–(d) and AUTOSET are not checked on this silicon; errors show as counter violations on the PC, not as a hang.
- ❓ The CPU FIFO probe relies on reading the RX FIFO without a received packet — it may not work (code 1); then use `FPRB`.
- 🟡 The speed after reset is taken from POWER.HSMode on reset and again on every SETUP.
- With `USB_INIT_LATE_FADDR`: FADDR is written on the EP0 flag after the reply (the SETUP flag itself is cleared at once) or after 3 ms.
- The stream and `usb_tx` do not mix: ring data waits for the end of the stream; so does the `STAT` reply.
- Charging: D+ is pulled up only after `usb_init()`; `usb_deinit()` releases it and powers the PHY down (as the firmware). There is no automatic
  "no host" release — the app decides itself (`configured`/`bus_resets` in the status).

## 10. Review fixes (`usb_musb_review.md`, 2026-11-08)
| item | what was done |
|---|---|
| 1 | FADDR as in the firmware (`delay 1 ms` → FADDR → `CSR0 = 0x48`); the old way — `USB_INIT_LATE_FADDR`; plus an enumeration loop in `usb_poll()` |
| 2 | `poll_budget` ≤ 30 ms (`MODE` and `usb_set_poll_budget`), a `usb_poll()` call ≤ 50 ms |
| 3 | AutoSet: check after 1 µs; with double buffering not armed by hand, only counted |
| 4 | after DMA stops in the middle of a chunk — "dirty FIFO" flag, FLUSHFIFO when EP1 is free |
| 5 | end of a chunk by `DMA_STA` + `BCNT_LEFT`, the queue end bit — with `DMA_IRQ_EN` enabled |
| 6 | `VEND0 = 1` only for the duration of a chunk; DMA pause and `VEND0 = 0` while working with EP0/RX |
| 7 | `STOP` with DMA — at once |
| 8 | a short OUT with a full ring — slot + NAK, not lost |
| 9 | suspend stops the stream (`stream_err = 1`), the stream is not fed during suspend |
| 10–12 | IN with wLength 0 — no data stage; wait for RxPktRdy = 0 (≤ 50 µs) before loading EP0; FS_ONLY → STALL on 6/7 |
| 13–14 | `FPRB` checks (HS, bounds), `usb_set_fifo_ram` only 4096/8192 |
| 15 | `STRT` after the end of a stream waits for the ZLP to be sent |
| 16 | GET_STATUS/HALT for non-existent endpoints — STALL |
| 17 | `ep0_buf` is stored as `u32[24]` |
| 18 | INTRUSBE = 0x07 (in the code too, as in the firmware) |

## 11. Zero copy: stream blocks straight from the CSI ring and the buffer (2026-11-08) — 🟡 built, not checked on the device
**Driver** (`usb_musb.c`): `usb_data_send_nc()` — the same built-in DMA job without a cache clean (only for memory that
the device wrote and the CPU only read); job tickets `usb_data_queued()` / `usb_data_done()` (running counters; a queue
reset counts dropped jobs as done). `USB_DATA_MAX` = 0x3FE00 — one job.

**CSI ring** (`fpga_csi.c`): before every frame 512 bytes of `CSI_PREFIX`: [0, 480) zeros — padding of the previous frame's block,
[480, 512) — room for the DPS2 header; another 512 bytes after the last slot. Up to 64 slots (`csi_ring_slots_fit`). Several
frames may be taken at once (`csi_ring_get` takes the next one, `csi_ring_release` returns the oldest taken one).

**Stream** (`stream.c`, USB + CSI or USB + buffer without CPU compression):
| Block | How it goes out | CPU copy |
|---|---|---|
| first block of a frame (frame ≤ 42 lines = the whole frame, otherwise 261 600 B) | the header is written into the 32 B before the frame; one job: header + frame + padding (zeros of the next prefix) | 0 |
| following blocks of a long frame | a 512 B "head" (header + first 480 B, copied) + a job straight from the frame of up to 0x3FE00 B; the last job may read up to 511 B past the end of the frame (the next slot's prefix = padding, the PC skips it) | 480 B per ≤ 262 KB (0.18 %) |
| buffer (raw) | the same with heads; a tail < 512 B — only via heads, DMA does not read past the end of the buffer | 0.18 % |
A frame returns to the ring when the job holding its end is done (ticket). The block format did not change: the PC side (`dps2usb.c`) is the same.
Zero-copy blocks are not kept for STREAM_RESEND: a request gets a block of kind 3 (reason 1). While the previous stream's jobs have not
gone out, a new STREAM_OPEN over USB answers E_BUSY (DMA is still reading the old capture memory).
**For 0 %: frame ≤ 42 lines** (`STREAM_OPEN` arg1 = 42 → 258 048 B, ~460 frames/s at 118.7 MB/s — ring polled every ≤ 2 ms).

**CRC** is the only CPU pass over the data (read only; the PC checks the CRC of every block). It used to be a byte table
(~6–8 cycles/B on Cortex-A7: chain load → xor → load) — ~30 % of the CPU at 47 MB/s; now slice-by-8 (8 KB of tables
in L1, ~2 cycles/B 🟡 estimate by instruction count) — ~8 % at 1.2 GHz. Cortex-A7 (ARMv7) has no hardware CRC-32: the CRC32 and
PMULL instructions are ARMv8 only; NEON vmull.p8 is a possible next step if 8 % turns out to be too much.

**STREAM_STAT** grew to 23 fields (92 B, the first 19 as before): [19] payload bytes copied by the CPU, [20] —
sent by DMA straight from the source, [21] µs in CRC of zero-copy blocks, [22] bit 0 "zero copy", the rest — number of such blocks.
Copy share = [19] / ([19] + [20]).

**To check on the device:** design 0xC2DA, `tools/csi_usb_test.py` (or `usb_rec_test.py csi`) with 42 lines per frame: reception
in C without CRC errors, ≥ 45 MB/s, STAT[19] = 0 (only gap blocks come from the ring); then 768 lines (heads, 0.18 %); buffer
`stream_cli.py --port usb2 --buffer ...` — comparison with memory. If DMA dislikes an address that is a multiple of 448 (head of a long frame) —
align the second part to 512 (n0 = 480 gives an offset of +480 from the frame).

**Additions to §11 (2026-11-08, after checking):**
- Built-in DMA address alignment: in the Allwinner BSP (`dpos350p/dl/usb_dma_bsp/sunxi_udc.c` `dma_write_fifo`, `sunxi_udc_dma.c`) the request address is passed as is (`req->req.dma` after `dma_map_single`), there is no alignment check; the datasheet has no registers; an internet search found no rule ❓. Therefore zero copy only for what is a multiple of 32: CSI block parts always (addresses ≡ −32·k mod 512), buffer — only from an address that is a multiple of 32 (otherwise the old path with a copy). Device check — `bench_q1.py --only usb_dma_capture` (buffer with an address that is a multiple of 32 and not of 512, compared with memory).
- The PC abandoned EP1 reception: `usb_data_stall_ms()` — ms without queue progress; `STREAM_OPEN` (any transport) refuses with E_BUSY while the queue moves, and drops it (`usb_data_drop`) after 2 s without progress. `usb_deinit` also drops the jobs.
- While USB jobs have not gone out (after STREAM_CLOSE DMA is still reading the capture buffer), `FPGA_CAPTURE` (0x0F53) and `BUF_STREAM` (0x0F54) answer E_BUSY.
- PC: `proto2.unpack_stat` parses fields 19–22 (`copy_bytes`, `direct_bytes`, `crc_us`, `zero_copy`, `zero_copy_blocks`, `copy_share`), 19-field replies as before; `usbrec` writes `zero_copy` into the summary; `usb_rec_test.py` prints a "zero copy" line and supports `buffer ADDR LEN` with a MEM_READ comparison.

## 12. CSI speed on long frames (first run: 768 lines 38.5 MB/s, CRC 15.6 % of the time) — 🟡 fixed, checked in the next run
**Cause (analysis):** a block of a long frame is two jobs (512 B head + up to 255.5 KB from the frame). The head goes out in ~11 µs,
and the next job starts only at the next queue service (`usb_data_service`), i.e. after the CRC
of the next block (~1 ms per 256 KB from DRAM). DMA sat idle during the CRC; with 42-line frames (one job per 258 KB block ≈ 5.5 ms)
the idle time was hidden — 44.9 MB/s. Copying the heads (480 B per 256 KB) — 0.2 %, not the cause.
**Done:**
- The CRC of a large block is computed in 16 KB pieces with queue service between them (`crc_svc`) — the next job
  starts within ~60 µs, the CRC runs in parallel with DMA.
- Measurement: `usb_data_idle_us()` — how long DMA waited with a job in the queue (STREAM_STAT [33]); CRC — [21].
- STREAM_OPEN arg3 **bit 12** (USB only, on PC request): data blocks carry a CRC of the header only (USB has its own CRC16 per
  packet), the CPU does not read the data at all; the recording description has `"data_crc":"header"`; PC: `NativeUsb.set_crc_hdr_only`
  (`usbrec` sets it from arg3), `tools/usb_rec_test.py` — `DPOS_NOCRC=1`. Full CRC by default.
- Not done: CRC on NEON — Cortex-A7 (ARMv7) has no PMULL/CRC32 (ARMv8 only); vmull.p8 with a hand-built 64-bit
  multiply promises no gain over slice-by-8 from DRAM (the limit is memory reads, ~4–5 cycles/B in the first run); slice-by-16 — ~10–20 %.

## 13. CSI 768 lines: header in place, waiting for short jobs and for the end of a job (2026-11-09) — 🟡 built, not checked on the device
**Where the time was lost (20 s runs):** bus lane 42 lines 45.04 MB/s, 768 lines 44.48, pattern (32 KB jobs, 1440 per s) 47.17,
built-in DMA without CSI 47.2 ✅ (§0). So CSI loses ~4.5 % not on the bus but in DMA idle time between jobs, which
counter [33] does not see (it counts only from the moment the CPU noticed the end of a job). Sources (model
`fw/tools/stream_host/zc_model.py`):
- `csi_ring_get` invalidates the cache of the whole frame (4.7 MB for 768 lines) without queue service. The supplier takes a frame right after
  the end of a job; if a short one came next (kind 3 or a 512 B head, ~11 µs), DMA stands still for the whole invalidation. Fit to
  both measurements: ~1 ns/B (≈ 4.7 ms per 768-line frame, 0.26 ms per 42-line frame) with R = 47.1 MB/s — the same as DMA without CSI 🟡.
- Short jobs (18 heads per 768-line frame + kind 3) — after the start the CPU went away, the next one started only at the next
  service.
**Done:**
- `usb_data_send_hp()`: the block header is written into the last 32 B of the previous block of the same frame **when the job starts**
  (the previous one has already been read completely — there is one DMA); the cache line is cleaned. CSI only (`SRC_CSI`); the P2 recording is not touched
  (resend reads it), buffer is user memory, it keeps the old heads. A block = one job, 0 copies, no heads. The frame
  is divided evenly: P + 32 ≡ 0 (mod 512), 4 718 592 = 18 × 248 800 + 240 192 (19 jobs + kind 3 instead of 38).
- Jobs ≤ 2 KB (`USB_SHORT_JOB`) are waited for at the start (≤ 60 µs), the next one starts at once.
- `usb_tail_wait` (stream.c): the queue is full and the running job has less than ~2 main-loop periods left (moving
  average, ≤ 500 µs) — wait for its end here and start the next one.
- Frame-take gate (`zc_take_ok`): a new frame is taken only if the running job has ≥ frame/16 B left (≤ 196 KB ≈
  4.2 ms) or there are ≤ 2 jobs in the queue.
- CRC in 8 KB pieces (was 16).
- STREAM_STAT [37] `usb_data_late_us()`: estimate of the invisible idle time (end of a job from the job's own speed → the moment it was
  noticed; only when the next one was waiting). The field is appended at the end (152 B); a PC with the old field list does not read it.
**The stream format did not change:** DPS2 blocks are the same (32 B header, data, padding to 512), the same CRC, consecutive numbers;
only the block lengths of a long frame change (≤ 261 600 instead of 262 112; `block_payload` in the description is still the maximum).
Resend of a zero-copy block — as before, kind 3 (reason 1).
**PC check:** `host/tests/test_stream_zc.py` — stream.c against a model of the DMA queue with delay (`stub_core.c`
`host_usb_lazy`: a job reads memory only while it runs, a frame returns by ticket): full CRC, data = pattern by index,
19 jobs + kind 3 per 768-line frame, 0 copies, the queue builds up to 31. The mutation "header written at queueing time" gives 216 bad CRCs
out of 241 — the test catches it ✅.
**Expected on the device (`bench_q1.py` 1.1):** 768 lines ≈ 47.1 MB/s (fit with R = 47.1), no lower than 45.4 with the worst fit
(R = 45.4, if DMA itself is slower with CSI); 42 lines — the same. Check: [33] + [37] should become ≈ 0.
**Follow-up after review (2026-11-09) — 🟡 built, not checked on the device:**
- [37] is no longer overstated: a job that was never caught running used to put its whole duration into [37]. Now
  the end is estimated from the speed of the last measured job (no faster than 47.2 MB/s), and the end of a short job seen by
  the wait at the start is taken as is (`usb_job_end_est`, `usb_musb.h`). Model `host/tests/test_usb_job_est.py`: the estimate is
  ≤ the real idle time and ≥ 85 % of it; the previous one overstated 4–5 times in scenarios with the CPU absent.
- The frame gate covers ≤ 196 224 B ≈ 4.17 ms of the ~4.7 ms invalidation estimate (768 lines): ~0.5 ms per frame (~0.5 %)
  remains and is visible in [37]. The "47.1 MB/s" expectation above does not account for it (≈ 46.9).
- `usb_data_send_hp` writes the header only into the capture buffer (`usb_hp_addr_ok`: 32-byte alignment, [p, p+32) inside MEM_POOL0),
  otherwise refusal. On refusal the stream takes back the block number and sends the same data with the same number through a copied head (`zc_unhdr`).
- **`U_IDMA_BC` remainder (open point ❓ 6):** the Allwinner BSP (`dpos350p/dl/usb_dma_bsp/sunxi_usb_bsp.h:132-133`) defines
  `USBC_REG_o_DMA_BC` and `USBC_REG_o_DMA_RESIDUAL_BC` at the same address `0x548+0x10n`: a read gives the remainder ✅. Whether it counts bytes taken
  from memory or bytes gone to the bus, the BSP does not say (its own `left_length` is disabled with `#if 0`, `transmit_length` returns the whole length)
  ❓. In any case the difference is ≤ the EP1 FIFO size (DMA puts into the FIFO, double buffer 2 × 512 B): ≤ 1 KB ≈ 22 µs — this is an error
  of the gate, of the tail wait and of [37], not of the data: the header is written only after the end of the job (INTS/CFG31), i.e. when DMA
  has taken the whole job from memory (bytes in the FIFO are already copied). A device measurement is not needed for safety.
**Second follow-up after review (2026-11-09) — 🟡 built, not checked on the device:**
- `job_service` looks at a large job right after the start (the same loop pass, ~1 µs). If BC is already lower by then
  by the FIFO prefetch (512–1024 B, ❓ above), the previous estimate took "its own speed" as 512 B / 1 µs — more than 20 times
  higher than the real one, and when the CPU was away, almost the whole duration of the job went into [37] (review test: 5514–5757 µs against
  a real 728).
- Now (`usb_job_end_est`, `usb_job_tpb_q16`, `usb_musb.h`): its own speed — only after ≥ 64 KB has gone, and from what has gone
  minus `USB_FIFO_LEAD` = 1024 B (the speed leans to the lower side); otherwise the end = the later of `t_look + left × tpb` and
  `t0 + len × tpb` (tpb — the last measured, no faster than 47.2 MB/s); and in any case no earlier than `t_look + left × 47.2 MB/s`.
- Model `main_usbest.c`: added a look at the start (`look0`) and BC running ahead by 512/1024 B (`pref*`, at 45/47.2/48 MB/s,
  with 6 ms absences and short jobs) and the review case (`early`). The estimate is ≤ the real DMA idle time and ≥ 85 % of it in all
  13 scenarios (0.906–0.961) ✅; the previous one overstated 4–5 times in scenarios with prefetch. Idle time is counted from the DMA end
  (BC = 0, INTS). Bus idle time (from the last byte out of the FIFO) with BC running ahead is shorter by ≤ 1 KB ≈ 22 µs per job:
  relative to it the estimate may be higher by that amount (up to 8 % in the model at 45 MB/s, ≤ 22 µs per job) 🟡 — the same BC uncertainty as above.
**Regression switches (2026-11-09) — 🟡 built, not checked on the device.** The `usb_pattern` regression 47.1 → 44.4 MB/s in one test run
is suspected to come from polling the built-in DMA registers added in that revision. For A/B in one session
without reinstalling — switches `usb_tune_set(mask, value)` (`usb_musb.h` `USB_TUNE_*`, 0 = the regressed revision; 0 by default after load),
from the PC — STREAM_STAT with `'TUNE'` (`docs/45` "STREAM_STAT TUNE"), in effect — STREAM_STAT [38]:
bit 0 `NO_TAIL` — without `usb_tail_wait` (as before: with a full queue, exit at once); bit 1 `TAIL_CSI` — wait only for CSI;
bit 2 `NO_LOOK` — `job_service` does not read BC/time while a job runs; bit 3 `CRC16K` — CRC in 16 KB pieces; bit 4 `NO_SHORT` —
no waiting for short jobs at the start. 0x1D = everything as in the earlier revision. `MODE`/`usb_set_opts` are untouched: they re-lay out the FIFO
and refuse during a pattern stream; the switches are only branches in the code, each position is a working path, and they can be changed
in mid-stream. The [33]/[37] accounting is moved into `struct usb_job_acct` (`usb_musb.h`, pure functions, the same calculation), so that the
queue model on the PC (`fw/tools/stream_host/stub_core.c`) computes it with the same code; `usb_data_est_reset()` (STREAM_OPEN) resets
the sums [33], [37] and the remembered speed — before, they ran from load time ([37] ≈ 16.28 s in every stream). The moving
average of the loop period for the tail window (`loop_avg_us`) is reset there too, so that the window does not carry over from the previous stream.
