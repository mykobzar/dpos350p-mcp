# FPGA bus, CSI1 with DMA and the scope8 data stream in the bare core (2026-11-08)

Files: `fpga_bus.c/.h` (bus on port E), `fpga_csi.c/.h` (CSI1 + DMA), `fpga_cmds.c/.h` (protocol commands 0x0F50…0x0F56,
buffer stream), `spi_esp.c` (`spi_esp_frame4`), `esp_link.c` (dispatcher, buffer-stream step), `power.c` (power-off through `fpga_bus`),
`mem.c` (pool 0 is no longer handed out — it is the capture buffer). PC check: `tools/fpga_csi_test.py`.
No stock firmware calls; every sequence repeats the stock functions (addresses below). Confidence: ✅ proven by the firmware code
or earlier experience on the device, 🟡 inference, ❓ to be checked on the device. **This code has not run on the device yet.**

## 1. Register bus (port E) — `fpga_bus.c`
| Line | Command mode | CSI mode (function 2) | Evidence |
|---|---|---|---|
| PE0 | strobe, data on the 0→1 edge | CSI_PCLK | `12` §1.1 ✅ |
| PE1 | output "send frame", always 0 except during capture | GPIO (same) | `fpga_stream_en/dis` 0x4003f9f8/0x4003fa04 ✅ |
| PE2 | R/W, 1 = write | CSI_HSYNC | ✅ |
| PE3 | C/D, 1 = command (register address) | CSI_VSYNC | ✅ |
| PE8..15 | D0..D7, CFG1 0 input / 0x11111111 output | 0x22222222 CSI_D4..D11 | `fpga_bus_mode` 0x40049094, `FUN_40065ef8` ✅ |

Transaction: a command byte (address), then N data bytes; multi-byte values — most significant first (`12` §1.2).

Rules (differences from the firmware are only towards safety):
- **Idle = "read":** PE0 = 1, PE1 = 0, PE2 = 0, PE3 = 0, D — input. Any stray PE0 edge (mode change, design load)
  is seen by the FPGA as a read; a write never happens (`scope8.v`: write only with PE2 = 1) 🟡.
- The CPU drives D only after PE2 = 1 (the FPGA stops driving D at once: `drive_bus = ~pe1 & ~pe2 & ~pe3`) and returns D to input
  before PE2 = 0 — no output contention. The firmware first sets D to output, then PE2 (`fpga_write_cmd` 0x4004927c).
- Read: strobe, **1 µs pause**, then read PE_DAT. The firmware reads right after the edge and gets the previous byte
  ("the first byte is garbage", `12` §1.2); scope8 updates `rd` 2–3 SCLK cycles (~50 ns) after the edge ✅ from `scope8.v`.
- Strobe low for 1 µs (the FPGA synchronises PE0 with its 59.4 MHz clock, > 34 ns needed). One byte ≈ 3–4 µs.
- Leaving CSI: PE1 = 0 → D to input → PE0/2/3 to GPIO with levels 1/0/0 (a PE0 edge = read). Entering CSI: from idle, then
  function 2; PE1 = 1 already sets `csi_capture`.
- FPGA lines 8/10 (protection chip) are not CPU pins and are unreachable from here; the FPGA flash is not reachable from the CPU at all.

## 2. CSI1 (`0x01CB4000`) and DMA — `fpga_csi.c`
Order as in `fpga_read_lane` 0x40040638 + the `csi_init` setup 0x400660c8 (`dpos_named.c:56440-57000`):

| Step | Register | Value | Source |
|---|---|---|---|
| clocks (if not on) | CCU `0x064` bit 8, `0x2C4` bit 8; `0x100` \|= 2; PLL_ISP `0x02C` bit 31, wait for bit 28; `0x134` = `0x81008000` | as the firmware | `csi_clk_init` 0x40065f48 ✅ |
| module reset (first time and after an error) | +0x00 EN: bit 0 → 0 → 1 | | `FUN_40065c68` ✅ |
| input format | +0x04 IF_CFG: bits 4:0 = 0, 9:8 = 0 (8 bit), 16 = 0, 17 = 1, 18 = 1, 19 = 0, 21 = 0 | structure `0x42e5549c` = {0,1,1,0} | `FUN_400658fc`, `FUN_40065954` ✅ |
| channel 0 | +0x44 CH0_CFG: 23:20 = 0 (raw), 19:16 = 0, 11:10 = 2; 9:8 untouched | | `FUN_400659d0` ✅ (the firmware takes 9:8 from an uninitialised byte) |
| size | +0x80 HSIZE = 6144 << 16; +0x84 VSIZE = lines << 16; +0x88 BUF_LEN = 6144 | | `probe.c` C_PROBE_STREAM, checked up to 1 160 lines (`36` §31) ✅ |
| interrupt | +0x70 INT_EN \|= 2; single capture: GIC line 116 off, the bit is polled (ring — §8) | | `csi_irq_setup` 0x40066054 ✅ |
| cache | clean+invalidate of the whole D-cache (set/way) before DMA | | 🟡 |
| address | +0x50 = address >> 2 | | `csi_set_dma_addr` 0x40066030 ✅ |
| start | +0x74 = 0xFF (status reset), bus → CSI, +0x08 = 1 (one frame), PE1 = 1 | | `csi_start_capture` 0x400660ac ✅ |
| end | +0x74 bit 1 (frame ready) or timeout; PE1 = 0, bus → commands, +0x08 = 0, +0x74 = 0xFF | | `csi_irq_handler` 0x40065eb0 ✅ |
| cache | invalidate the buffer by address (speculative reads during DMA) | | 🟡 |

VSIZE limit — 13 bits: 8 191 lines × 6 144 = 50 MB; the buffer holds 5 120 lines (30 MiB). A 5 120-line frame at 118.7 MB/s ≈ 265 ms.
Capture time — 24 MHz ticks from start to the "frame ready" bit.

## 3. Buffer map
| Area | What |
|---|---|
| `0x40100000…0x41EFFFFF` (30 MiB, pool 0) | **capture buffer** `CAP_BUF_LO/HI`; `mem_alloc` no longer hands it out |
| line k | `0x40100000 + offset + k × 6144` — 6 144 consecutive bytes, in arrival order |

Mode `0x7E` bit 7 (FIFO): continuous stream, no losses at line joins (`36` §33). Without bit 7, 16 samples of 6 160 are lost between
lines (0.26 %, `36` §31). The counter (bit 1) is continuous across lines in both modes.

## 4. Commands (DPOS-PC protocol, `21`; numbers little-endian; GET_INFO capability bit `1 << 18`)
| Code | Name | Request | Reply |
|---|---|---|---|
| 0x0F50 | FPGA_ARM | u32 usercode (0 = withdraw permission) | u32 armed, u32 id (0 no design / 1 stock ID / 2 scope8 signature), u8 id[8] |
| 0x0F51 | FPGA_REGW | u8 reg, u8 data[1..256] | — (reg. 0x03 "power off" is forbidden) |
| 0x0F52 | FPGA_REGR | u8 reg, u8 n 1..255 | n bytes; without permission only reg. 0x01, n ≤ 8 |
| 0x0F53 | CAPTURE_STREAM | u8 mode (reg. 0x7E, bit 0 is set automatically), 3 bytes 0, u32 lines 1..5120, u32 timeout ms (0 = 3000, ≤ 8000), u32 offset in the buffer (multiple of 64) | u32 addr, len, lines, ticks (24 MHz), err (0 ok, 1 timeout, 2 arguments, 3 PLL), int_sta, buf_sta, mode |
| 0x0F54 | BUF_STREAM | u32 addr, u32 len (DRAM, multiple of 4), u32 frame size (0 = 8172, 12…8172), u32 CS pause µs (0 = 80) | u32 SCLK Hz, u32 data per frame, u32 frames |
| 0x0F55 | BUF_STAT | [u32 1 = stop] | u32 running, addr, len, sent, frames, errors, elapsed_us, data per frame, SCLK |
| 0x0F56 | FPGA_STATUS | — | u32 armed, usercode, ID refusals, captures, buffer from, buffer to, max lines, u8 id[8], last capture (32 bytes as for 0x0F53) |
| 0x0F57 | BUF_WRITE | u32 offset in the capture buffer, data 1…1020 B (MAX_REQ − 4) | u32 offset, u32 written. Capture buffer 0x40100000…0x41F00000 only (otherwise E_RANGE); while a stream from memory is running (BUF_STREAM over this area or a v2 stream) — E_BUSY. No FPGA permission needed (RAM only). For uploading real recordings from the PC: `host/dpos2/real_cli.py` |

A capture writes reg. 0x7E = mode before the frame and 0x7E = 0 after. The PCLK delay (reg. 0x79 bit 3) and the rest are set by the PC with FPGA_REGW
(FIFO: window 42…120 steps from zero, `36` §34; `~/.dpos350p/scope_cal/USERCODE_pe.json`). Read the data with MEM_READ
(up to 64 KiB per request) or BUF_STREAM.

**BUF_STREAM:** SPI frames of type 4, like the pattern 0x0F40, run between exchanges (60 ms slices, 2.5 ms pause before an exchange). Payload
of frame k: `u32 W_k` (number of its first word in the stream: ESP 0.10.x takes the first word as a continuity counter and puts
it into the UDP datagram header `DPTS, seq, word`), `u32 data offset in the area`, then the data. PC: the word at position p → frame
`p // (data/4 + 2)`, drop the two service words. The ESP's "lost words" counters on such a stream do not mean losses if
the W_k numbers are consecutive. Starting the pattern (0x0F40) stops the buffer stream; BUF_STREAM while the pattern runs is refused.

## 5. Write permission: scope8 only
**The scope8 ID register deliberately repeats the stock one** — `A5 A5 5A 5A` (`scope8.v:193`, `12` §1.2) ✅, so the design
cannot be told apart by the ID alone. JTAG is not reachable from the CPU; only the ESP sees USERCODE. What was done:
1. FPGA_ARM carries the USERCODE that the PC read from the ESP (`F.jtag(0x13, 32)`, `int.from_bytes(…, 'little')`). Only
   codes from `FPGA_USERCODES` are accepted (now `0x0000C2D6` and its byte spelling `0xd6c20000`; a new build — `-DFPGA_USERCODES=…`);
   the stock `0x000084D0` (`36` §0) is always refused.
2. Plus the ID: 8 reads of reg. 0x01 must give `A5 A5 5A 5A A5 A5 5A 5A` (scope8 has a 2-bit byte counter) — what the stock design returns
   on reads 5…8 ❓ (check `fpga_csi_test.py id` with the stock design — read only, like the firmware's `fpga_check_id`).
3. Before every command that needs permission the ID is read again; a mismatch withdraws the permission. A new client on the ESP withdraws it too.
A gap remains 🟡: if the ESP reloads the stock design (`/api/fpga/reload`) while the same client still holds permission, the ID will not show it.
Fix — a signature read register in the next design build (for example 0xF0 → `'S' '8'` + version; service block in `46` §2).

## 6. How to check (safe order)
1. Device on the charger, stock design. Launcher → `BARE.BIN` (the app answers `bare0`). The core does not access the FPGA by itself.
2. `python3 tools/fpga_csi_test.py id` — 8 bytes of reg. 0x01 with the **stock** design (read only). Record them: if not
   `a5 a5 5a 5a a5 a5 5a 5a`, the signature of item 5.2 tells the designs apart.
3. Loading scope8: `python3 tools/fpga_load_key.py path/to/esp.sh` while the bare app runs (the script sees it is not the launcher and continues). During the load the FPGA outputs are high-impedance: the power latch
   is released and the ESP key holds the button (`36` §34) — the CPU does nothing with the bus meanwhile, its PE0..3 are idle outputs,
   D is an input: no output contention. After the load scope8 drives D in the idle "read" state — the CPU listens, again without contention.
   The ESP channel may be silent during JTAG — the core backs off to once per second.
4. `fpga_csi_test.py cap 64 0x83 81` — permission, PCLK delay 81, FIFO + counter, 64 lines, 0 errors expected, ~3.3 ms.
   Then `cap 5120 0x83 81` (30 MiB, ~265 ms). Then `cap 64 0x80 81` — real data of bus lane 0 (`0x80 | lane<<4`).
5. `fpga_csi_test.py udp 640 0x83 81` — 3.9 MB through SPI → ESP → UDP, compared with MEM_READ (0 differences; UDP losses are rare, 0.004 %).

If step 4 gives err = 1 (timeout): look at int_sta (bits 2–4 CSI FIFO overflow) and change the PCLK delay; line 1 on the screen.

## 7. Risks
- The code has not run; a CSI error gives a timeout (≤ 8 s, the 16 s watchdog does not fire), not damage: DMA writes only
  into the given buffer of pool 0 (the address is checked) 🟡.
- The +0x74 flags are polled with the GIC line masked — in the firmware bit 1 was also set by the interrupt; whether the status
  latches without an IRQ ❓ (on Allwinner usually yes). If not — a timeout at step 4, harmless.
- Register 0x7E and every write — only with permission. Reg. 0x03 is not written by a command; power-off is the app's button.

## 8. Interrupt-driven ring
Reason: the ring used to be served by polling from the main loop, and any long pass
(60 ms ESP slice, USB, screen, SPI timeout) delayed the address switch. Now it is a handler of GIC line 116, as in the stock firmware
(`csi_irq_setup` 0x40066054: handler, line enable; `FUN_400669e0`: ICFGR = 0 — level ✅).

| What | How | Confidence |
|---|---|---|
| when CPU interrupts are open | only while the ring runs: `ring_go` → `csi_irq_attach` (registration, ICFGR level, clear pending, ISENABLER, `cpsie i`) before `fpga_stream(1)`; `csi_ring_stop` → `csi_irq_detach` (`cpsid i`, ICENABLER, ICPENDR) before `CSI_CAP = 0` | ✅ code |
| first action of the handler | read INT_STA; on VSYNC — write BUFA = `cand_bufa` (the slot after next is chosen in advance); then reset the status by writing one, read counter +0x94; bookkeeping afterwards | ✅ listing: 34 instructions from `exc_irq` to the `str` into BUFA |
| what the handler writes in `cr` | latched, pending, cand/cand_bufa, started, latched_no, st[] FREE→NEXT→WRITING→READY, no[], q[qh], qh, bad[], lost, of_err, polls_late, time bounds and counters | ✅ |
| what the consumer writes | qg, qt, st[] READY→FREE, cand (if there was a reset slot), last_flags, bad_frames — under `csi_irq_lock` (a few dozen instructions); frame cache invalidation — outside | ✅ |
| VSYNC count | `ACC_CLK_CNT` (+0x94, bits 31:24, 8 bits, differences modulo 256) with `CSI_EN` bit 2 (count) and bit 3 (on VSYNC), V3s datasheet 6.1.4.1, 6.1.4.24; `ITNL_CLK_CNT` (23:0) — 24 MHz ticks since the last VSYNC → exact VSYNC time and VSYNC → BUFA delay. The time rule is a check: a count outside its bounds or 0 on VSYNC → the counter is not trusted (flag 16 / 8), then the time rule applies | ❓ on the device (datasheet) |
| storm | more than 2 interrupts per frame at twice the rate + 16 per window (1 ms or the period) → line off, the ring continues by polling, flag 2, all frames with flag bit 0 | ✅ model |
| line does not arrive | the VSYNC/"frame ready" bit has been set for 2 ms with no interrupts → line off, polling, flag 4 | ✅ model |
| fallback — polling | `csi_ring_poll` (as before, but BUFA right after reading the status): when there is no interrupt (storm, dead line, x86 benches without `csi_irq_attach`) | ✅ |
| time in the handler | `time_ticks()`: CNTPCT — one read; CNT64/timer 1 — under `cpsid i` (`timer.c`) | ✅ code; which source on the device ❓ |
| VFP/NEON | the handler chain (`exc_irq`, `irq_dispatch`, `csi_irq`, `service`, `time_ticks`, `slot_addr`, `csi_irq_line_off`, `__aeabi_uldivmod`, `__udivmoddi4`, `tick0`) — no VFP/NEON instructions per the listing | ✅ listing |

Worst storm outcome (the bit does not clear): the ring runs by polling, frames may be delivered incomplete — each with flag bit 0,
the count is marked (`vs_resets` > 0, flag 2); the core does not hang (interrupts on line 116 are off, the 1 ms tick works).
