/* Stock DPOS350P firmware 2025-06-19 (eGON.EXE sha256 e6f44860…, loaded at 0x40000000).
 * Addresses verified statically, see dpos350p/docs/ and docs/20_patch_design.md. */
#pragma once
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

#define FW_F_OPEN          0x40059b8cu /* int f_open(FIL*, const char*, u8 mode)       */
#define FW_F_READ          0x40059f7cu /* int f_read(FIL*, void*, u32 btr, u32 *br)     */
#define FW_F_CLOSE         0x4005a694u /* int f_close(FIL*)                              */
#define FW_DCACHE_CLEAN    0x4006a550u /* void dcache_clean_all(void)                    */
#define FW_UI_DISPATCH     0x40052098u /* void ui_dispatch(void) — main-loop callee      */
#define FW_TOUCH_EVENT     0x42e68bbcu /* u8: 1 = press, 2 = release (set by touch_poll) */

#define FA_READ            0x01
