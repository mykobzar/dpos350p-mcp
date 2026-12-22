/* Contract launcher → app, C4 (dpos350p/docs/57_loader_c4.md, 41 §2 and §5b). Plain layouts only: this header is shared by
 * the launcher (patch/plugin/loader_c4.c, built inside the stock firmware) and the core (fw/core/bootinfo.c). Little-endian.
 * Change a layout → raise BOOTINFO_CONTRACT. */
#pragma once

#define BOOTINFO_CONTRACT   1u

/* ---- app descriptor: in the app image (.rodata), found by the launcher by magic + check (57 §2) ---- */
#define APPDESC_MAGIC       0x31584144u         /* "DAX1" */
#define APPDESC_CHECK_BASE  0xC4C4C4C4u         /* check = BASE - sum(words 0..6) */
#define APPDESC_NEED_FPGA   (1u << 0)           /* fpga_usercode must be running when the app starts (else refuse) */
#define APPDESC_NEED_CAL    (1u << 1)           /* refuse without /cal/<SID>_<USERCODE>.cal */
#define APPDESC_RELOAD_FPGA (1u << 2)           /* load the design even if the same USERCODE already runs */

struct app_desc {
	unsigned magic;                             /* APPDESC_MAGIC */
	unsigned contract;                          /* lowest BOOTINFO_CONTRACT the app understands */
	unsigned size;                              /* sizeof(struct app_desc) = 32 */
	unsigned fpga_usercode;                     /* 16-bit USERCODE of the design the app needs; 0 = whatever runs */
	unsigned flags;                             /* APPDESC_* */
	unsigned caps;                              /* app's own capability bits (free use) */
	unsigned reserved;                          /* 0 */
	unsigned check;                             /* APPDESC_CHECK_BASE - sum(words 0..6) */
};

/* ---- boot information block: written by the launcher right before the jump (57 §3) ---- */
#define BOOTINFO_ADDR       0x43700000u         /* block; data (calibration) from BOOTINFO_DATA */
#define BOOTINFO_DATA       0x43701000u
#define BOOTINFO_END        0x43800000u         /* area end = app region start: the app must not hand this area out */
#define BOOTINFO_MAGIC      0x31494244u         /* "DBI1" */
#define BOOTINFO_SIZE       512u

#define BI_REASON_SCREEN    1u                  /* tap in the menu */
#define BI_REASON_PC        2u                  /* APP_START from the PC (USB or Wi-Fi) */

#define BI_F_FPGA_LOADED    (1u << 0)           /* the launcher loaded the design now (else it was already running) */
#define BI_F_FPGA_SIG       (1u << 1)           /* a valid signature 0x6C was read after the start (fpga_sig) */
#define BI_F_CAL            (1u << 2)           /* calibration file present and loaded (cal range) */
#define BI_F_USB_ON         (1u << 3)           /* the launcher's USB device was attached (D+ pulled up) */
#define BI_F_USB_HOST       (1u << 4)           /* ... and a host had reset/resumed it (FW_USB_CONNECTED) */
#define BI_F_CHARGING       (1u << 5)           /* charge flag (FPGA reg 2 bit 0, as last read by the firmware) */
#define BI_F_SID            (1u << 6)           /* sid[] read */

#define BI_MAX_USED         8u

struct bi_range { unsigned addr, len; };

struct bootinfo {
	unsigned magic;                             /*   0 BOOTINFO_MAGIC */
	unsigned contract;                          /*   4 BOOTINFO_CONTRACT */
	unsigned size;                              /*   8 BOOTINFO_SIZE */
	unsigned crc;                               /*  12 CRC-32 (zlib) of bytes 16..size-1 */
	char launcher[16];                          /*  16 build name, NUL-padded ("launcher8") */
	unsigned reason;                            /*  32 BI_REASON_* */
	unsigned tick_ms;                           /*  36 firmware tick at the jump */
	unsigned fw_check;                          /*  40 firmware signature check result (0 = the expected firmware) */
	unsigned flags;                             /*  44 BI_F_* */
	/* app */
	struct bi_range app;                        /*  48 loaded image (payload) */
	unsigned app_entry;                         /*  56 offset of plugin_init */
	unsigned app_sum;                           /*  60 word sum from the header (checked) */
	unsigned app_desc_off;                      /*  64 offset of struct app_desc in the image; 0xFFFFFFFF = none */
	char app_path[48];                          /*  68 "/apps/NAME.BIN" */
	/* FPGA */
	unsigned fpga_usercode;                     /* 116 USERCODE wanted by the app (descriptor), 0 = any */
	unsigned fpga_jtag_usercode;                /* 120 read over JTAG by the ESP after the load (0 if not loaded now) */
	unsigned fpga_jtag_status;                  /* 124 JTAG status register after the load */
	unsigned fpga_image_len;                    /* 128 /fpga/<USERCODE>.bin length, 0 if not loaded now */
	unsigned fpga_image_crc;                    /* 132 its CRC-32 */
	unsigned fpga_load_ms;                      /* 136 JTAG load time at the ESP */
	unsigned char fpga_id[8];                   /* 140 bus reg 0x01, 8 reads */
	unsigned char fpga_sig[8];                  /* 148 bus reg 0x6C, 8 reads (zeros without a signature) */
	/* calibration (41 §5b, file format: 54) */
	struct bi_range cal;                        /* 156 file bytes in the boot area; len 0 = none */
	unsigned cal_crc;                           /* 164 CRC-32 of the file as read (the file has its own inner CRC) */
	unsigned sid[4];                            /* 168 chip SID, 4 words at 0x01C23800 (57 §5) */
	/* hardware as left by the launcher */
	unsigned fb_addr;                           /* 184 front buffer scanned by the LCD */
	unsigned short fb_w, fb_h;                  /* 188 */
	unsigned fb_stride;                         /* 192 bytes per line */
	unsigned fb_format;                         /* 196 1 = RGB565 */
	unsigned esp_link;                          /* 200 1 = the ESP answered over SPI in the launcher (C4 frames worked) */
	/* memory: ranges the app must not hand out (the boot area itself is used[0]) */
	unsigned n_used;                            /* 204 */
	struct bi_range used[BI_MAX_USED];          /* 208 */
	unsigned reserved[(BOOTINFO_SIZE - 272) / 4];   /* 272 zeros */
};

#ifdef __cplusplus
static_assert(sizeof(struct bootinfo) == BOOTINFO_SIZE, "bootinfo size");
#else
_Static_assert(sizeof(struct bootinfo) == BOOTINFO_SIZE, "bootinfo size");
_Static_assert(sizeof(struct app_desc) == 32, "app_desc size");
#endif

/* SID (57 §5): U-Boot arch/arm/include/asm/arch-sunxi/cpu_sun4i.h: SUNXI_SID_BASE 0x01c23800 for SoCs other than
 * A83T/H3/H5/A64 (V3s included); arch/arm/mach-sunxi/cpu_info.c sunxi_get_sid() reads 4 words at +0, +4, +8, +12. */
#define SID_BASE            0x01C23800u

/* File names (57 §4, 54): /fpga/XXXXXXXX.bin and /cal/<SID 32 hex>_XXXXXXXX.cal, XXXXXXXX = USERCODE, 8 upper-case hex
 * digits (%08X, e.g. 0000C2DA). */
