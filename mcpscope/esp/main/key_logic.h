// M1-A (mcpscope, ESP module spec 2.14 §5.3, §5.4; Ch-007): decisions about the power-button switch that holds the device power on — pure functions
// without ESP-IDF and without pins. Built into the firmware (main.c includes key_logic.c) and on the PC (test/test_key_logic.c); the behaviour
// of the firmware as a whole — the lines test test/lines (scenarios key_*).
//
// The "hold" key (s_btn_hold in main.c) is pressed by FPGA design loading via frames 7/8 (fs_task) and by /api/button?hold=1 (direct PC path,
// spec §5.5). It has no time limit (spec §5.4 item 2, Lin-4). It is released only like this:
//  1. by rule 5.3 — FPGA pin 6 holds the power: over JTAG with RESET = 1, IDCODE 0x1100481B and SAMPLE were read, where the
//     control cell of pin 6 (chain bit 6) = 0 — the pin is an output, and the data cell (bit 7) = 1 (BSDL gw1n_9c_eq176: bit 7 — IOL3B,
//     pin 6; bit 6 — its control, 1 = input; FPGA pin map §5). Checked at the end of each FPGA design load
//     (frames 7/8 and HTTP), nowhere else: the ESP module has no decision of its own;
//  2. by a "release the key" command from the requester (intentional power-off — an exception to rule 5.3): frame 10 op 6 and POST
//     /api/button/release — unconditionally, at any time; /api/button?ms=0 — the same, but while the JTAG flag is taken (FPGA design load,
//     JTAG read, restart checks the key) it answers 409 and does not touch the key (M1-S return 1, review M-2);
//  3. RESET = 0 for longer than KEY_OFF_US in a row (intentional device power-off) — key_off_step; a reset pulse (100 ms), noise and any
//     read of 1 restart the countdown.
#pragma once
#include <stdint.h>

#define KEY_OFF_US    5000000LL   // spec §5.3: "the processor reset line is at zero for longer than 5 seconds"
#define KEY_GAP_US      50000LL   // without an edge counter: a gap between reads longer than this — continuity not proven
#define KEY_WATCH_US    10000     // step of the RESET watcher while the hold key is pressed (esp_timer), us

// Watcher of "RESET = 0 in a row". since = 0 — no countdown.
struct key_off {
    int64_t since;      // time of the first read of 0 in the current series
    int64_t last;       // time of the previous read
    uint32_t edges;     // RESET edge counter (interrupt, lines.c s_ln_rst_edges) at the start of the series
};

// Next read: now — time, level — RESET now, edges — RESET edge counter, edges_ok — the edge interrupt works
// (otherwise continuity is checked by the gaps between reads). → 1 if RESET = 0 in a row for at least KEY_OFF_US: any edge
// after the start of the series (pulse 0 → 1 → 0 between reads) or a read of 1 restarts the series.
int key_off_step(struct key_off *k, int64_t now, int level, uint32_t edges, int edges_ok);
static inline void key_off_reset(struct key_off *k) { k->since = 0; k->last = 0; k->edges = 0; }

// Rule 5.3: whether to release the hold key based on the FPGA read. reset_on — RESET = 1 before and after the read (and the JTAG operations
// not aborted); id_ok — IDCODE 0x1100481B; ctl6 — control cell of pin 6 (0 = output); pin6 — level of pin 6.
// → 1 only if reset_on && id_ok && ctl6 == 0 && pin6 == 1.
int key_rule_release(int reset_on, int id_ok, int ctl6, int pin6);
