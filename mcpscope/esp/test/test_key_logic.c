// M1-A: hold-key decisions (main/key_logic.c) on the PC, per the ESP module spec (hold-key rules). Run via run_tests.sh.
// key_rule_release: all 16 input combinations — release only with RESET = 1, IDCODE, pin 6 an output (control 0) at level 1.
// key_off_step: RESET = 0 continuously for >= 5 s — 1; a 100 ms pulse, a read of 1, an edge between reads (counter), a gap in reads
// without the counter — the series restarts; the 5 s boundary.
#include <stdio.h>
#include "key_logic.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)
#define S 1000000LL
#define MSX 1000LL

// Feeds reads every step us from t0 to t1 with level lvl and counter e; -> time of the first "1" (or -1).
static long long feed(struct key_off *k, long long t0, long long t1, long long step, int lvl, unsigned e, int eok)
{
    for (long long t = t0; t <= t1; t += step)
        if (key_off_step(k, t, lvl, e, eok)) return t;
    return -1;
}

int main(void)
{
    int n = 0;
    for (int m = 0; m < 16; m++) {
        const int on = m & 1, id = m >> 1 & 1, ctl = m >> 2 & 1, pin = m >> 3 & 1;
        const int want = on && id && !ctl && pin;
        CHECK(key_rule_release(on, id, ctl, pin) == want, "rule %d%d%d%d", on, id, ctl, pin);
        n++;
    }
    CHECK(!key_rule_release(1, 1, 0, -1) && !key_rule_release(1, 1, -1, 1), "rule: -1 (not read) does not release");
    for (int eok = 0; eok <= 1; eok++) {
        struct key_off k;
        key_off_reset(&k);
        // exactly 5 s in a row: fires no earlier than 5 s from the first read of 0, no later than one step after
        long long t = feed(&k, 100 * S, 110 * S, 10 * MSX, 0, 7, eok);
        CHECK(t >= 105 * S && t <= 105 * S + 10 * MSX, "eok=%d: 5 s — fired at %lld", eok, t);
        // 100 ms pulse: 0 for 100 ms, then 1 — does not fire; then 4.99 s — neither
        key_off_reset(&k);
        CHECK(feed(&k, 0, 100 * MSX, 10 * MSX, 0, 1, eok) < 0, "eok=%d: 100 ms pulse", eok);
        CHECK(feed(&k, 110 * MSX, 200 * MSX, 10 * MSX, 1, 2, eok) < 0, "eok=%d: 1", eok);
        CHECK(feed(&k, 210 * MSX, 210 * MSX + 4990 * MSX - 10 * MSX, 10 * MSX, 0, 3, eok) < 0, "eok=%d: 4.98 s", eok);
        // 4.9 s, one read of 1, 4.9 s — no
        key_off_reset(&k);
        feed(&k, 0, 4900 * MSX, 10 * MSX, 0, 1, eok);
        key_off_step(&k, 4910 * MSX, 1, 2, eok);
        CHECK(feed(&k, 4920 * MSX, 9820 * MSX, 10 * MSX, 0, 3, eok) < 0, "eok=%d: 4.9 + 1 + 4.9", eok);
        n += 4;
    }
    // edge between reads (counter grew) — the series restarts, only with a working interrupt
    struct key_off k;
    key_off_reset(&k);
    feed(&k, 0, 3 * S, 10 * MSX, 0, 1, 1);
    long long t = feed(&k, 3 * S + 10 * MSX, 20 * S, 10 * MSX, 0, 3, 1);
    CHECK(t >= 8 * S + 10 * MSX && t <= 8 * S + 20 * MSX, "glitch (counter): fired at %lld, expected ~8.01 s", t);
    // without the counter: a gap in reads > 50 ms — the series restarts
    key_off_reset(&k);
    feed(&k, 0, 3 * S, 10 * MSX, 0, 0, 0);
    t = feed(&k, 3 * S + 60 * MSX, 20 * S, 10 * MSX, 0, 0, 0);
    CHECK(t >= 8 * S + 60 * MSX && t <= 8 * S + 70 * MSX, "60 ms gap without counter: fired at %lld", t);
    // without the counter: a 40 ms gap — the series continues
    key_off_reset(&k);
    feed(&k, 0, 3 * S, 10 * MSX, 0, 0, 0);
    t = feed(&k, 3 * S + 40 * MSX, 20 * S, 10 * MSX, 0, 0, 0);
    CHECK(t >= 5 * S && t <= 5 * S + 40 * MSX, "40 ms gap without counter: fired at %lld", t);
    // time 0 (first read at moment 0) is not "no series"
    key_off_reset(&k);
    t = feed(&k, 0, 6 * S, 10 * MSX, 0, 0, 1);
    CHECK(t >= 5 * S && t <= 5 * S + 10 * MSX, "start at 0: %lld", t);
    n += 4;
    printf(fails ? "key_logic: %d FAIL\n" : "key_logic: OK (%d groups)\n", fails ? fails : n);
    return fails != 0;
}
