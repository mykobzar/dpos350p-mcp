// M1-A: hold-key decisions — see key_logic.h. No ESP-IDF and no pins.
#include "key_logic.h"

int key_off_step(struct key_off *k, int64_t now, int level, uint32_t edges, int edges_ok)
{
    const int64_t prev = k->last;
    k->last = now;
    if (level) {                                   // RESET = 1: device is on, no countdown
        k->since = 0;
        return 0;
    }
    const int broken = edges_ok ? edges != k->edges : (prev && now - prev > KEY_GAP_US);
    if (!k->since || broken) {                     // start of a series (or an edge / a gap — continuity not proven)
        k->since = now ? now : 1;
        k->edges = edges;
        return 0;
    }
    return now - k->since >= KEY_OFF_US;
}

int key_rule_release(int reset_on, int id_ok, int ctl6, int pin6)
{
    return reset_on && id_ok && ctl6 == 0 && pin6 == 1;
}
