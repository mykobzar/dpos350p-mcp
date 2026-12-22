/* RADIO, R4-zh (RF-12): link with the PC via the ESP module over Wi-Fi — for checks of the app on the device.
 * Screenshot (MEM_READ of the frame buffer), app state, request to exit to the loader, touches from the PC.
 * Exchange with the ESP — unchanged copy of the base core core/spi_esp.c; the DPOS-PC frame — unchanged copy of core/proto.c; this module
 * replaces the base esp_link.c (that one pulls in streaming, FPGA commands, calibration — RADIO does not need them).
 * Everything runs in the app main loop, without interrupts; writes nothing to disk (RF-5); contains NO battery protection
 * (the only battery protection is radio/radio_batt.c, the module only reads batt_guard_state()).
 * Details: protocol, touch rules, integration — below and in link.c. */
#pragma once
#include "hw.h"

/* Build switches (via -D in mk.sh):
 * LINK_ENABLE       1 — link present (default); 0 — all functions empty, SPI/ESP do not get into the image (release without the link).
 * LINK_TOUCH_GUARD  what to do with a touch from the PC in a "guarded" area (the UNMUTE button, set by the app via link_guard):
 *                   0 — REFUSE (default): the PC gets E_STATE, the app does not see the touch;
 *                   1 — pass it to the app with the LINK_EV_GUARDED flag: the app does not execute it but shows
 *                       the request "press UNMUTE on the device" — only a finger on the device turns the sound on;
 *                   2 — no guard: a touch from the PC = a finger touch (sound can be turned on from the PC). */
#ifndef LINK_ENABLE
#define LINK_ENABLE 1
#endif
#ifndef LINK_TOUCH_GUARD
#define LINK_TOUCH_GUARD 0
#endif

/* Touch from the queue: ev — bits */
#define LINK_EV_DOWN    0x01u            /* 1 — finger pressed, 0 — released */
#define LINK_EV_GUARDED 0x10u            /* only with LINK_TOUCH_GUARD 1: the point is in a guarded area — do not execute */
#define LINK_EV_REMOTE  0x80u            /* always: the touch came from the PC (not from the panel) */

/* link_poll result — bits */
#define LINK_P_TOUCH  0x01u              /* there are touches in the queue (link_take_touch) */
#define LINK_P_REBOOT 0x02u              /* the PC asked to exit to the loader, the reply was delivered to it (link_take_reboot) */
#define LINK_P_CLIENT 0x04u              /* a client is connected to the ESP module */

#define LINK_GUARDS   4u                 /* number of guarded areas */
#define LINK_LOG_SIZE 8192u              /* link log ring, bytes of text (V4: 8 KB — auto-range steps are not pushed out over minutes of polling) */

void link_init(void);                    /* state only; the SPI0 bus is taken at the first link_poll */
/* One exchange pass. Does not wait for the PC; if there is nothing to do — returns at once (~1 µs). A new exchange step (≤ ≈ 2.4 ms at
 * 40/100 MHz) starts only while the budget budget_us is not used up; the first step of a pass always runs, so the worst case
 * of one call ≈ max(budget_us, 2.4 ms) (+ 50 ms of the SPI bus watchdog on a controller failure — not expected). */
u32 link_poll(u32 budget_us);
/* App state block: returned whole in GET_STATUS (after the 80-byte header, up to 8 KB) and readable with MEM_READ.
 * Most convenient — text "key=value\n" (radio_pc.py prints it as is). The address must be in DRAM; 0 — no block. */
void link_set_status(const void *p, u32 len);
/* Next touch from the PC: 1 — present (*x, *y — screen points, *ev — LINK_EV_*), 0 — queue empty. */
int link_take_touch(int *x, int *y, int *ev);
/* Guarded area id (0…LINK_GUARDS-1); w = 0 or h = 0 — remove. Checked when the command is received and once more when handed out. */
void link_guard(u32 id, int x, int y, int w, int h);
/* 1 — once, after the PC received the reply to REBOOT: the app exits by ITS OWN exit path (like the EXIT button). */
int link_take_reboot(void);
/* Line into the link log (ring in RAM, read from the PC; not written to disk — RF-5). */
void link_log(const char *s);
