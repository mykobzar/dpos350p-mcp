/* Stock DPOS350P 2025-06-19: addresses used by the stage-1 plugin (in addition to ../loader/fw.h).
 * Evidence: dpos350p/dpos_named.c, docs 00 §3, 10–13, 21_protocol.md. */
#pragma once
#include "fw.h"

typedef signed short s16;
typedef signed int s32;
typedef unsigned long long u64;
typedef signed long long s64;

#define REG8(a)  (*(volatile u8 *)(a))
#define REG16(a) (*(volatile u16 *)(a))
#define REG32(a) (*(volatile u32 *)(a))

/* USB (sunxi udc, stock CDC ACM) */
#define FW_CDC_ECHO        0x4006d830u /* void Cdc_OnOut_Echo(u8 *buf, u32 len) — called from USB IRQ via thunk 0x4006d884 */
#define FW_USB_WRITE       0x4006ab30u /* int usb_write(u32 ep, const void *buf, int len): 0 ok, -1 no link/timeout */
#define FW_USB_INIT        0x4006b6a4u /* int usb_init(u32 type): 1 HID, 2 CDC, 4 MSC; -1 if already that type */
#define FW_USB_TYPE        0x42e68d1fu /* u8 g_usb_type (0 after boot and after usb_msc_exit) */
#define FW_USB_CONNECTED   0x42e68cf4u /* u32: 1 after bus reset/resume, 0 on suspend/disconnect */
#define FW_USB_EXIT        0x4006b728u /* void usb_device_exit(void): PHY clocks off, usb_type = 0 (second half of usb_msc_exit) */
#define FW_CHARGE_READ     0x4004a278u /* void fpga_read_charge_flag(void): FPGA register 2 bit 0 → u8 FW_CHARGE_FLAG */
#define FW_CHARGE_FLAG     0x405455e1u /* u8: 1 = the charger has given QC voltage (lightning on the battery icon) */

/* main loop / UI */
#define FW_MAIN_HOOK_SITE  0x4003477cu /* bl ui_dispatch, patched by stage 0 to bl 0x40093f00 */
#define FW_LOADER          0x40093f00u
#define FW_FRAME_COUNTER   0x405454b4u /* u32, ++ each main-loop pass */
#define FW_TOUCH_ABORT     0x42e68bc7u /* u8, apply/acquire bail out when != 0 (reset by touch_poll) */
#define FW_TOUCH_CUR_X     0x42e68bb0u /* u16 x2 */
#define FW_TOUCH_PRESS_X   0x42e68bb4u /* u16 x2 — hit-test coordinates */
#define FW_TOUCH_REL_X     0x42e68bb8u /* u16 x2 */
#define FW_TOUCH_DOWN      0x42e68bbdu /* u8 finger on screen */
#define FW_TOUCH_PENDING   0x42e68bc4u /* u8 event taken by ui_dispatch (set by touch_poll on event) */
#define FW_FB_FRONT        0x41fb8fe8u /* RGB565 1022x600, stride 0x7fc, scanned by LCD */
#define FW_FB_BACK         0x41bfbf68u /* drawing target, copied to front by gfx_present each frame */
#define FB_W 1022
#define FB_H 600
#define FB_STRIDE 0x7fc

/* settings (00_OVERVIEW §3) */
#define FW_RUN_STATE       0x40544ea4u /* u8 0 run, 1 stop */
#define FW_CH1_BASE        0x40544ea6u /* enabled; +1 coupling, +2 probe, +3 vdiv_idx, +4 fft, +8 bw */
#define FW_CH2_BASE        0x40544f6au
#define CH_OFF_COUPLING 1
#define CH_OFF_PROBE    2
#define CH_OFF_VDIV     3
#define CH_OFF_FFT      4
#define CH_OFF_BW       8
#define FW_CH1_POS         0x40544ec8u /* s32 px, centre 0xfa (offset from base differs per channel!) */
#define FW_CH2_POS         0x40544f88u
#define FW_TRIG_MODE       0x405450e2u /* u8 0 auto, 1 single, 2 normal */
#define FW_TRIG_EDGE       0x405450e3u
#define FW_TRIG_SOURCE     0x405450e4u
#define FW_TRIG_LEVEL      0x405450e6u /* s16 px */
#define FW_TRIG_HF         0x405450ecu
#define FW_TIMEBASE_IDX    0x405453f0u /* u8 12..42 */
#define FW_SRATE_MSA       0x405453a0u /* u64 Sa/s*1000 per channel */
#define FW_POINTS          0x40545118u /* u32 n per channel */
#define FW_SEGMENTS        0x405453b8u /* u16 */
#define FW_HIRES           0x405454c8u
#define FW_XY              0x405454bau
#define FW_CURSORS         0x4054566au /* .. 0x4054567f */
#define FW_VIEWING_FILE    0x405454cdu
#define FW_BATTERY         0x405455e0u /* u8 0..10 (🟡) */
#define FW_VDIV_TABLE      0x40545d58u /* u64 uV[13] */
#define FW_CH1_SAMPLES     0x42ac7cf4u /* u16[n], Y px * 64 */
#define FW_CH2_SAMPLES     0x42b29f44u
#define FW_MEAS_CH1        0x40545810u /* s64[12]; CH2 at +0x60 */

/* .wav serializer */
#define FW_WAV_PACK        0x40045714u /* void wav_pack(void) → g_ser_buf, size *0x405455dc */
#define FW_SER_BUF         0x408a526cu
#define FW_WAV_SIZE        0x405455dcu

/* apply functions (main-loop context only) */
#define FW_SYSCONFIG_EXEC  0x4003e708u /* void(void): horizontal+vertical+trigger apply unless touch_abort */
#define FW_SET_TIMEBASE    0x4003be50u /* void set_timebase(u8 idx) */
#define FW_TRIG_50PCT      0x4006382cu /* void trigger_level_50pct(void) */
#define FW_AUTOSET         0x4004c7c4u /* void(void) — entry loads r0 then falls into 0x4004c7c8 (🟡) */
#define FW_GEN_APPLY       0x4004d18cu /* void gen_apply(void) */
#define FW_GEN_WAVE        0x42e4287eu /* u8; +2 freq u32 Hz, +6 ampl mV, +0xa offset mV, +0xe duty permille */

/* USB descriptors used by the stock CDC mode (read at request time by FUN_4006d7dc / FUN_4006cfe4) */
#define FW_CDC_CFG_DESC    0x4008c79cu /* 75 bytes: cfg, IAD(+8), iface0(+17), CDC func, EP 0x82, iface1(+52), EP 0x81, EP 0x01 */
#define FW_CDC_DEV_DESC    0x40095414u /* 18 bytes, VID:PID 8888:2222 */
#define CFG_OFF_IAD_CLASS    13        /* 0x02 → 0xff */
#define CFG_OFF_IF0_CLASS    22        /* 0x02 → 0xff */
#define CFG_OFF_IF1_CLASS    57        /* 0x0a → 0xff */
#define DEV_OFF_CLASS        4         /* 0x02 → 0x00 */

/* sunxi usbc (MUSB-like) registers, base 0x01c19000 (FUN_4006c5c0/c5cc, FUN_4006c9a8/c9fc) */
#define USBC_INDEX         0x01c19042u /* u8 selected endpoint */
#define USBC_TXFIFOSZ      0x01c19090u /* u8: size 2^(n+3) in bits 0..3, bit 4 double buffer */
#define USBC_TXFIFOADD     0x01c19092u /* u16: start address / 8 */
#define USBC_RXFIFOSZ      0x01c19094u
#define USBC_RXFIFOADD     0x01c19096u
#define USBC_TXCSR         0x01c19082u /* u16 (selected EP): bit 0 packet ready to send, bit 1 FIFO not empty; FUN_4006cddc writes 0x2048 */

/* New endpoint 1 FIFO layout (layout A, as in Linux sunxi musb; docs 20 §4.4): no overlap with EP0 or each other */
#define EP1_OLD_RX_FIFOSZ  0x17        /* what the old firmware sets: 1024 x 2 @0x000 (RX), @0x400 (TX) */
#define EP1_OLD_RX_FIFOADD 0x000
#define EP1_OLD_TX_FIFOSZ  0x17
#define EP1_OLD_TX_FIFOADD 0x080
#define EP1_NEW_TX_FIFOSZ  0x06        /* 512 x 1 */
#define EP1_NEW_TX_FIFOADD (64 >> 3)   /* right after EP0 (0x000..0x03f) */
#define EP1_NEW_RX_FIFOSZ  0x06
#define EP1_NEW_RX_FIFOADD (576 >> 3)

/* UI */
#define FW_WIN_INVALIDATE  0x4003cd44u /* void win_invalidate_from(u32 window_id, u8 fallback): mark the window and all above it
                                          for redraw; the firmware calls it with 3 (bottom panel CH1/CH2/HOR/…) after setting changes */
#define WIN_BOTTOM_PANEL   3

/* SPI NOR (W25Q16, 2 MB) — read only. CPU transfer through the SPI0 FIFO (0x01c68000, no DMA: cache-coherent);
 * the FPGA is on port PE, not SPI0 (docs 12 §1). Called by the firmware from the main loop only (settings, presets, calibration). */
#define FW_SPI_FLASH_READ  0x40043620u /* int spi_flash_read(u32 bus = 0, u32 addr, void *buf, u32 len): 0 ok, -1 error */
#define NOR_SIZE           0x00200000u

/* FatFs directories (used by CheckAndUpdateNewSystem 0x4004f134 to scan "0:" for *.iso) — for the launcher's /apps list */
#define FW_F_OPENDIR       0x4005aa2cu /* int f_opendir(DIR *dp (80 bytes), const char *path) */
#define FW_F_READDIR       0x4005ab48u /* int f_readdir(DIR *dp, FILINFO *fno): 0 ok; fno->fname[0] == 0 at the end */
#define FW_F_CLOSEDIR      0x4005ab20u /* int f_closedir(DIR *dp) */
#define FATFS_DIR_SIZE     80
#define FILINFO_SIZE       282         /* u64 fsize, u16 fdate, u16 ftime, u8 fattrib, char altname[13], char fname[256] */
#define FILINFO_FNAME      26
#define FILINFO_FSIZE      0
#define FILINFO_FATTRIB    12          /* 0x10 = directory */

/* Drawing with the firmware's own routines (launcher menu): select target, colour, then rectangles / text */
#define FW_GFX_TARGET_BACK 0x400342dcu /* void gfx_target_back(void): draw into the back buffer (copied to the LCD by gfx_present) */
#define FW_GFX_SET_COLOR   0x4002ea38u /* void gfx_set_color(u32 0x00RRGGBB) */
#define FW_GFX_FILL_RECT   0x4002ecc4u /* void gfx_fill_rect(u32 x, u32 y, int w, int h) */
#define FW_GFX_TEXT        0x4002ce7cu /* void gfx_draw_text(s16 x, u16 y, const char *s) — current colour and font */
#define FW_GFX_TEXT_WIDTH  0x4002d164u /* int gfx_text_width(const char *s) — pixels in the current font */
#define FW_GFX_SET_FONT    0x4002ccccu /* void gfx_set_font(const void *font); the UI's font is 0x42e64a98 (GUI_Init, docs 11 §2) */
/* 2.6.0 (menu design §4): two text fonts of the stock firmware for the loader menu. Structures built by GUI_Init 0x400344e0 ->
 * FUN_4002dc4c -> FUN_4002ccd8 (dpos_named.c:8156-8186): type byte +0 = 1, strip pointer +0x4bc, strip width +2, cell height +4
 * (both from the strip header, FUN_4002dcac). S — the font the menu has always been drawn with (inherited, 0 different dots against a
 * device frame); L — 17-dot font for item names, never drawn by the loader before 2.6.0 (draw_menu checks its structure first). */
#define FW_FONT_S          0x42e658d8u
#define FW_FONT_S_STRIP    0x40072d78u /* header 04 35 00 0f: width 1077, cell height 15 (dpos350p_exe.bin) */
#define FW_FONT_L          0x42e65d98u
#define FW_FONT_L_STRIP    0x4006ddecu /* header 04 6b 00 12: width 1131, cell height 18 (dpos350p_exe.bin) */
#define FW_FONT_STRIP_OFF  0x4bcu
#define FW_GFX_FONT_CUR    0x42e68c74u /* const void *: the font in use, written only by gfx_set_font (dpos_named.c:8144-8149) */
/* L2-S rework 1 (review N-2): OUT EP receive buffer of the stock handler FUN_4006b17c - the USB packet is read here, then
 * our usb_rx copies it into the ring (docs/20_patch_design.md:115; docs/03: g_usb_rx_buf 0x42e6845c, g_usb_rx_len 0x42e68d04 -
 * the next variable, room for 2216 bytes); an EP1 HS packet - up to 512 bytes (DAT_40095470[ep]). */
#define FW_USB_RX_BUF      0x42e6845cu
#define FW_USB_RX_BUF_LEN  512u
#define FW_GFX_PRESENT     0x4003442cu /* void gfx_present(void): back → front + D-cache clean (for apps that take over) */

/* Apps that take over the instrument (23_launcher_plan.md L5): they run their own loop instead of the main loop
 * (FUN_40034700: touch_poll, ui_dispatch, ui_render_and_present) and call what it calls themselves. */
#define FW_TOUCH_POLL      0x40049a9cu /* void touch_poll(void): GT911 at most every 16 ms; polls only while FW_TOUCH_PENDING == 0 */
#define FW_POWER_POLL      0x4004a448u /* void power_poll(void): charge flag, LRADC average once a second → level, level 0 →
                                          "Low battery" + power off; auto power-off check. Called by ui_render_and_present every frame */
#define FW_AUTOOFF_REARM   0x4004a1d0u /* void autooff_rearm(void): auto power-off deadline = g_autooff_min * 60000 + now */
#define FW_REBOOT          0x40067574u /* void Sys_WatchdogReset(void): arms WDOG0 (0x01c20ca0, ~0.5 s, whole system) and returns */
#define FW_TICK_MS         0x42e68cd8u /* u32 ms: ++ in the timer-0 IRQ FUN_40042c64; timer 0 = OSC24M / 24000 → 1 kHz */
#define FW_BATT_LEVEL      0x405455e0u /* u8 0..10 (batt_level_calc 0x4004a2d0) */
#define FW_CHARGING        0x405455e1u /* u8 bit 0 from the FPGA (fpga_read_charge_flag 0x4004a278) */

/* More FatFs (exFAT build: FSIZE_t is u64) — for DOOM's files (23_launcher_plan.md L6). Evidence: docs/_BRIEF.md, dpos_named.c */
#define FW_F_WRITE         0x4005a1d4u /* int f_write(FIL*, const void*, u32 btw, u32 *bw) */
#define FW_F_LSEEK         0x4005a6ccu /* int f_lseek(FIL*, u64 ofs) — ofs in r2:r3 */
#define FW_F_UNLINK        0x4005ad8cu /* int f_unlink(const char *path) */
#define FW_F_MKDIR         0x4005aed4u /* int f_mkdir(const char *path) */
#define FIL_SIZE           0x250       /* obj … flag +0x30, err +0x31, fptr u64 +0x38, clust +0x40, sect +0x44, buf[512] +0x50 */
#define FIL_OBJSIZE        0x10        /* u64 file size */
#define FIL_FPTR           0x38        /* u64 read/write pointer */
#define FA_WRITE           0x02
#define FA_CREATE_ALWAYS   0x08
#define FA_OPEN_ALWAYS     0x10

/* GT911 over the firmware's I2C (gt911_read_point 0x400498e4 reads only the first point; GT911 reports up to 5) */
#define FW_GT911_READ      0x400498d4u /* void gt911_i2c_read(u32 reg, void *buf, u32 len) */
#define FW_GT911_WRITE     0x400498c4u /* void gt911_i2c_write(u32 reg, const void *buf, u32 len) */
#define GT911_STATUS       0x814e      /* bit 7 buffer ready, bits 0..3 points; write 0 after reading */
#define GT911_POINTS       0x814f      /* 8 bytes per point: id, x u16, y u16, size u16, reserved */

/* USB strings (24 LATER item 7): string descriptors in RAM, served by FUN_4006d078; the CDC device descriptor 0x40095414.
 * Index 2 is broken in the firmware (bLength forced to min(wLength, 38) → "V3S USB Devices̞V3"), 1/3 → 0x40095360, 4 → 0x40095380,
 * 5 → 0x400953a0, 6 → 0x400953c0. The firmware sends wLength bytes; the host uses bLength. */
#define FW_USB_STR_1       0x40095360u /* 32 bytes: manufacturer (also index 3 and the MS OS 0xEE request) */
#define FW_USB_STR_4       0x40095380u /* 32 bytes, unused by the firmware's descriptors */
#define FW_USB_STR_5       0x400953a0u /* 32 bytes + the unused slot 6 after it */
#define FW_USB_CDC_DEV_DESC 0x40095414u /* 18 bytes; +14 iManufacturer, +15 iProduct, +16 iSerialNumber */
/* SPI NOR primitives (the ones spi_flash_read 0x40043620 and the status read 0x40043494 use; bus 0) */
#define FW_SPI_CS_LOW      0x4004302cu /* void spi_cs_low(u32 bus) */
#define FW_SPI_XFER        0x40043360u /* int spi_xfer(u32 bus, const u8 *tx, u32 txlen, u8 *rx, u32 rxlen): < 0 error */
#define FW_SPI_CS_HIGH     0x40043088u /* void spi_cs_high(u32 bus) */
#define NOR_CMD_UNIQUE_ID  0x4b        /* W25Q16JV Read Unique ID: 4Bh + 4 dummy bytes → 64-bit factory ID (read only) */

/* Decoder view (dpos350p/docs/28_decoder_ui.md, UI0): the plugin replaces the end-of-frame present with its own compose step. */
#define FW_PRESENT_CALL    0x4003cf78u /* in ui_render_and_present: bl gfx_present = 0xebffdd2b; → bl FW_CAVE_STUB = 0xeb015fa0 */
#define FW_CAVE_STUB       0x40094e00u /* 8 free bytes in the image cave after stage 0 (0x40093f00..0x400940d3): ldr pc,[pc,#-4]; .word fn */
#define PRESENT_CALL_OLD   0xebffdd2bu
#define PRESENT_CALL_NEW   0xeb015fa0u
#define FW_WAIT_ABORT_CALL 0x4003fcf8u /* in wait_acq_done (0x4003fcc0): bl touch_check_abort = 0xeb002782; → bl FW_CAVE_STUB2 = 0xeb015442 */
#define FW_CAVE_STUB2      0x40094e08u /* the next 8 free bytes of the cave */
#define WAIT_CALL_OLD      0xeb002782u
#define WAIT_CALL_NEW      0xeb015442u
#define FW_TOUCH_CHECK_ABORT 0x40049b08u /* void touch_check_abort(void): in the capture wait — a touch ends the wait */
#define FW_TOUCH_FLAGS     0x42e68bb0u /* +0x14 abort latched, +0x15 stop waiting, +0x16 aborting allowed, +0x17 g_touch_abort */
#define FW_WIN_TABLE       0x42e64520u /* window id: 14 bytes at +id*14: +0 open, +1 redraw, +2 persist (0 = popup), +4 continuous, +6 x, +8 y, +10 w, +12 h (u16) */
#define FW_WIN_STACK       0x42e68bcau /* u8[20] open window ids (0 = empty); 0x42e68bc8 top id, 0x42e68bc9 top index */
#define SCOPE_X 0                      /* window 5: 0,48 950x503; automatic-measurement row inside it at y 518..543 */
#define SCOPE_Y 48
#define SCOPE_W 950
#define SCOPE_H 503
/* Fonts (gfx_set_font arguments, built at runtime by GUI_Init; heights to read on the instrument): 0x42e658d8 (63 calls),
 * 0x42e65418, 0x42e66258, 0x42e64f58, 0x42e64a98 (GUI_Init default), 0x42e66bd8. Screen: big digits 17 px, small labels 10 px. */

/* Arbitrary waveform (24 INSTR 5): our own period through the firmware's generator upload (13 §1.2) */
#define FW_GEN_UPLOAD      0x4004ed18u /* void gen_upload_fpga(void): fs = N·f (≤125 MHz; <2500 → ×10 range), loads buffer + amp/offset codes */
#define FW_GEN_BUF         0x42e4093au /* u16[≤2000] one period, 14-bit codes around 0x2000 */
#define FW_GEN_N           0x42e4287au /* u16 points in the period */
#define FW_GEN_SPAN        0x42e428b4u /* u32 digital PEAK of the wave: code = 0x2000 ± span (8000, less for small amplitudes) */

/* Keying the generator output (24 INSTR 6): the 8-bit FPGA command bus on port PE (13 §1.2); main loop only (no IRQ users) */
#define FW_FPGA_WRITE_CMD  0x4004927cu /* void fpga_write_cmd(u32 cmd) */
#define FW_FPGA_WRITE_DATA 0x40049214u /* void fpga_write_data(u32 byte) */
#define FW_FPGA_READ_DONE  0x4003f9d0u /* void fpga_read_done(void): FPGA cmd 10, bit 0 → g_acq_done (what wait_acq_done polls) */
#define FW_ACQ_DONE        0x40544ea0u /* u8 g_acq_done */
#define FW_GEN_AMP_CODE    0x42e428bcu /* u32 amplitude code the firmware sends with FPGA cmd 0x31 (A·1.2, ≥ 330) */
#define AVS_CTRL           0x01c20c80u /* AVS counters: bit 1 enables counter 1 */
#define AVS_CNT1           0x01c20c88u /* counter 1: 500 kHz (divider 0x17 in 0x01c20c8c; the firmware's delay_us reads it ×2 —
                                          FUN_40042e2c, confirmed on the instrument 2026-10-27); delay_us() zeroes it */
