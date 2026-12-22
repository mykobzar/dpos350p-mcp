// M1-B: test of the ESP module network logic (per the ESP module spec, network rules S1–S8) on the PC — the real main/net_logic.c.
// Rule-based scenarios and a random walk checking properties at every step. Run: test/run_tests.sh.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "net_logic.h"

static int g_checks, g_fails, g_sc;
static const char *g_name;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL [%s] line %d: ", g_name, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define SC(n) do { g_name = (n); g_sc++; } while (0)
#define S_(s) ((int64_t)(s) * 1000000LL)

// Executor model (like main.c net_step): air and access point; one supervision step every 2 s.
struct world {
    struct net_state st;
    int64_t now;
    int home_set, home_air, temp_air, ap_on, ap_ok, clients;
    unsigned busy;
    int ap_on_n, ap_off_n, go_home_n, connects, reboots;
    int pending_up;            // the attempt succeeds after 1 step
};

static void w_init(struct world *w, int home_set, int home_air)
{
    memset(w, 0, sizeof(*w));
    w->home_set = home_set; w->home_air = home_air; w->ap_ok = 1;
    net_init(&w->st, 0);
    w->ap_on = !home_set && w->ap_ok;           // main.c wifi_start: home network not set — access point at once
    if (home_set) w->pending_up = home_air;     // first attempt — wifi_start (sta_apply)
}
static int w_target_air(const struct world *w) { return w->st.temp ? w->temp_air : w->home_set && w->home_air; }
static void w_step(struct world *w)
{
    w->now += S_(2);
    // air: the connected target vanished — event "connection lost"; an expected connection — "address obtained"
    if (w->st.connected && !w_target_air(w)) net_ev_down(&w->st, w->now);
    if (!w->st.connected && w->pending_up) {
        w->pending_up = 0;
        if (w_target_air(w)) net_ev_up(&w->st, w->now); else net_ev_down(&w->st, w->now);
    }
    struct net_in in = {.now_us = w->now, .home_set = w->home_set, .ap_on = w->ap_on, .ap_ok = w->ap_ok, .ap_clients = w->ap_on ? w->clients : 0,
                        .busy = w->busy};
    int a = net_decide(&w->st, &in);
    CHECK(!(a & ~(NET_A_CONNECT | NET_A_GO_HOME | NET_A_AP_ON | NET_A_AP_OFF)), "unknown action 0x%x (there is no restart)", a);
    if (a & NET_A_GO_HOME) { w->go_home_n++; net_target(&w->st, w->now, 0); w->pending_up = 1; }
    if (a & NET_A_AP_ON) { CHECK(!w->ap_on, "access point brought up twice"); w->ap_on = 1; w->ap_on_n++; }
    if (a & NET_A_AP_OFF) { CHECK(w->ap_on, "access point taken down while not up"); w->ap_on = 0; w->ap_off_n++; }
    if (a & NET_A_CONNECT) { w->connects++; w->pending_up = 1; }
}
static void w_run(struct world *w, int sec) { for (int64_t end = w->now + S_(sec); w->now < end;) w_step(w); }

static void sc_boot_no_home(void)
{
    SC("S3: home set, absent since power-on — access point after 30 s; waits and searches; no restart");
    struct world w;
    w_init(&w, 1, 0);
    w_run(&w, 28);
    CHECK(!w.ap_on, "access point earlier than 30 s");
    w_run(&w, 4);
    CHECK(w.ap_on && w.ap_on_n == 1, "no access point after 32 s");
    CHECK(net_mode(&w.st, w.ap_on, w.home_set) == NET_MODE_AP, "mode %d", net_mode(&w.st, w.ap_on, w.home_set));
    int c0 = w.connects;
    w_run(&w, 3600);
    CHECK(w.ap_on && w.ap_on_n == 1 && w.ap_off_n == 0, "access point stays for an hour");
    // pause NET_RETRY_S — from the result of a failed attempt (net_ev_down); in the model the result comes one 2 s step later: an attempt every 10 s
    CHECK(w.connects - c0 >= 3600 / (NET_RETRY_S + 2) - 2 && w.connects - c0 <= 3600 / NET_RETRY_S + 2, "S4: attempts per hour %d", w.connects - c0);
    SC("S4: client on the access point — attempts less often (30 s)");
    w.clients = 1;
    c0 = w.connects;
    w_run(&w, 600);
    CHECK(w.connects - c0 >= 600 / NET_RETRY_AP_S - 2 && w.connects - c0 <= 600 / NET_RETRY_AP_S + 2, "attempts in 10 min with a client %d", w.connects - c0);
    SC("S4: home appeared — connection; access point stays while there is a client; without a client — taken down after 60 s");
    w.home_air = 1;
    w_run(&w, 40);
    CHECK(w.st.connected && w.st.home_seen, "did not connect within 40 s");
    w_run(&w, 300);
    CHECK(w.ap_on, "access point taken down with a client present");
    w.clients = 0;
    w_run(&w, 2);
    CHECK(!w.ap_on, "client left, online > 60 s — access point not taken down");
    CHECK(net_mode(&w.st, w.ap_on, w.home_set) == NET_MODE_HOME, "mode");
}

static void sc_boot_home_ok_then_lost(void)
{
    SC("R-32: home was present and vanished mid-operation — no access point, waits; a day without network — no restart and no access point");
    struct world w;
    w_init(&w, 1, 1);
    w_run(&w, 10);
    CHECK(w.st.connected && w.st.home_seen && !w.ap_on, "S2: on home network after 10 s");
    w_run(&w, 300);
    w.home_air = 0;
    int c0 = w.connects;
    w_run(&w, 86400);
    CHECK(!w.ap_on && w.ap_on_n == 0, "R-32: access point brought up on network loss mid-operation");
    CHECK(w.connects - c0 >= 86400 / (NET_RETRY_S + 2) - 3, "S2: attempts to home per day %d", w.connects - c0);
    CHECK(net_mode(&w.st, w.ap_on, w.home_set) == NET_MODE_HOME, "mode");
    SC("network returns — connection without access point");
    w.home_air = 1;
    w_run(&w, 20);
    CHECK(w.st.connected && !w.ap_on && w.ap_on_n == 0, "did not return to the network");
}

static void sc_lost_with_ap_up(void)
{
    SC("home found while the access point is up and vanished before it was taken down — access point is taken down (not needed), no new one");
    struct world w;
    w_init(&w, 1, 0);
    w_run(&w, 40);
    CHECK(w.ap_on, "no access point");
    w.home_air = 1;
    w_run(&w, 20);
    CHECK(w.st.connected && w.ap_on, "connected, access point still present");
    w.home_air = 0;
    w_run(&w, 4);
    CHECK(!w.ap_on && w.ap_off_n == 1, "access point not taken down after losing the found home network");
    w_run(&w, 3600);
    CHECK(!w.ap_on && w.ap_on_n == 1, "R-32: access point brought up again");
    SC("same with a client on the access point — it stays until the client leaves");
    w_init(&w, 1, 0);
    w_run(&w, 40);
    w.home_air = 1; w.clients = 1;
    w_run(&w, 40);
    w.home_air = 0;
    w_run(&w, 100);
    CHECK(w.ap_on, "access point taken down with a client present");
    w.clients = 0;
    w_run(&w, 2);
    CHECK(!w.ap_on, "client left — access point not taken down");
}

static void sc_unset(void)
{
    SC("S3: home not set — access point at once (startup); without access point (turned off) — brought up at the first step");
    struct world w;
    w_init(&w, 0, 0);
    CHECK(w.ap_on, "access point not up at startup");
    w.ap_on = 0;
    w_step(&w);
    CHECK(w.ap_on, "no access point at the first step");
    int c0 = w.connects;
    w_run(&w, 600);
    CHECK(w.connects == c0, "connection attempts without home: %d", w.connects - c0);
    CHECK(net_mode(&w.st, w.ap_on, 0) == NET_MODE_AP && net_mode(&w.st, 0, 0) == NET_MODE_NONE, "modes");
    SC("S6: access point without password (ap_ok = 0) — never brought up");
    w_init(&w, 0, 0);
    w.ap_ok = 0; w.ap_on = 0;
    w_run(&w, 600);
    CHECK(!w.ap_on && w.ap_on_n == 0, "access point up with ap_ok = 0");
    w_init(&w, 1, 0);
    w.ap_ok = 0;
    w_run(&w, 600);
    CHECK(!w.ap_on, "access point up with ap_ok = 0 (home set)");
}

static void sc_home_changed(void)
{
    SC("home set again by command (wrong password) — S3 count restarts: access point 30 s after the change");
    struct world w;
    w_init(&w, 1, 1);
    w_run(&w, 100);
    CHECK(w.st.home_seen, "online");
    w.home_air = 0;                 // "wrong password" — for the model the same as unreachable
    net_home_changed(&w.st, w.now);
    w.pending_up = 1;
    CHECK(!w.st.home_seen && !w.st.temp, "after the change");
    w_run(&w, 28);
    CHECK(!w.ap_on, "access point earlier than 30 s after the change");
    w_run(&w, 4);
    CHECK(w.ap_on, "new home did not connect for 32 s — no access point");
    SC("forget home — access point at once");
    w_init(&w, 1, 1);
    w_run(&w, 20);
    w.home_set = 0;
    net_home_changed(&w.st, w.now);
    w_step(&w);
    CHECK(w.ap_on, "no access point after \"forget\"");
}

static void sc_temp(void)
{
    SC("S5: temporary network — temp mode, access point not needed; gone for 60 s — back home (home was present — no access point)");
    struct world w;
    w_init(&w, 1, 1);
    w_run(&w, 20);
    w.temp_air = 1;
    net_target(&w.st, w.now, 1);
    w.pending_up = 1;
    w_run(&w, 10);
    CHECK(w.st.connected && w.st.temp && net_mode(&w.st, w.ap_on, 1) == NET_MODE_TEMP, "on temporary");
    w.temp_air = 0;
    w_run(&w, 56);
    CHECK(w.st.temp && w.go_home_n == 0, "left temporary earlier than 60 s");
    w_run(&w, 8);
    CHECK(!w.st.temp && w.go_home_n == 1, "did not return home after 64 s");
    w_run(&w, 10);
    CHECK(w.st.connected && !w.ap_on && w.ap_on_n == 0, "home, no access point");
    SC("S5 + S3: temporary from the access point (home absent since power-on) — access point taken down without clients; temporary gone — home, access point again");
    w_init(&w, 1, 0);
    w_run(&w, 40);
    CHECK(w.ap_on, "access point");
    w.temp_air = 1;
    net_target(&w.st, w.now, 1);
    w.pending_up = 1;
    w_run(&w, 70);
    CHECK(w.st.connected && w.st.temp && !w.ap_on, "on temporary, access point taken down");
    w.temp_air = 0;
    w_run(&w, 70);
    CHECK(!w.st.temp && w.ap_on && w.ap_on_n == 2, "home absent since power-on — access point again (episodes %d)", w.ap_on_n);
    SC("S5: restart — home again (net_init: no \"temporary\" target)");
    net_init(&w.st, 0);
    CHECK(!w.st.temp && !w.st.home_seen && !w.st.install, "after startup");
}

static void sc_busy(void)
{
    SC("S7: network change commands during a protected operation — \"busy\"; refusal count");
    struct net_state st;
    net_init(&st, 0);
    CHECK(net_cmd_allowed(&st, 0) && st.refused == 0, "without an operation — allowed");
    const unsigned all[] = {NET_BUSY_UPDATE, NET_BUSY_FPGA, NET_BUSY_INSTALL, NET_BUSY_UPDATE | NET_BUSY_FPGA};
    for (int i = 0; i < 4; i++) CHECK(!net_cmd_allowed(&st, all[i]), "busy 0x%x — allowed", all[i]);
    CHECK(st.refused == 4, "refusals %u", st.refused);
    CHECK(!strcmp(net_busy_name(NET_BUSY_UPDATE), "update") && !strcmp(net_busy_name(NET_BUSY_FPGA), "fpga") &&
          !strcmp(net_busy_name(NET_BUSY_INSTALL), "install") && !strcmp(net_busy_name(0), ""), "names");
    SC("install flag (per the ESP module spec): set and cleared only by a PC command; never clears by itself; ESP module startup — cleared");
    CHECK(net_busy(&st, 0, 0) == 0, "absent at first");
    net_install(&st, 1);
    CHECK(net_busy(&st, 0, 0) == NET_BUSY_INSTALL, "set");
    {   // a day of supervision steps with the flag: neither net_decide, nor net_busy, nor network events clear it
        struct net_in in = {.home_set = 1, .ap_ok = 1, .busy = NET_BUSY_INSTALL};
        for (int64_t t = S_(10); t < S_(86400); t += S_(2)) {
            in.now_us = t;
            if (t % S_(600) == 0) net_ev_down(&st, t);
            if (t % S_(600) == S_(100)) net_ev_up(&st, t);
            net_decide(&st, &in);
            if (net_busy(&st, 0, 0) != NET_BUSY_INSTALL) { CHECK(0, "flag cleared by itself at %lld s", (long long)(t / 1000000)); break; }
        }
    }
    net_install(&st, 1);
    CHECK(net_busy(&st, 0, 0) == NET_BUSY_INSTALL, "set again");
    net_install(&st, 0);
    CHECK(net_busy(&st, 0, 0) == 0, "not cleared by command");
    net_install(&st, 1);
    net_init(&st, S_(90000));
    CHECK(net_busy(&st, 0, 0) == 0, "flag remained after ESP module startup");
    CHECK(net_busy(&st, 1, 1) == (NET_BUSY_UPDATE | NET_BUSY_FPGA), "update and load");
    SC("S7: temporary vanished during an operation — does not go home; operation ended — goes");
    struct world w;
    w_init(&w, 1, 1);
    w_run(&w, 20);
    w.temp_air = 1;
    net_target(&w.st, w.now, 1);
    w.pending_up = 1;
    w_run(&w, 10);
    w.temp_air = 0;
    w.busy = NET_BUSY_FPGA;
    w_run(&w, 3600);
    CHECK(w.st.temp && w.go_home_n == 0, "left temporary during FPGA design load");
    w.busy = 0;
    w_run(&w, 2);
    CHECK(!w.st.temp && w.go_home_n == 1, "operation ended — did not go home");
    SC("S7: access point not taken down during an operation (no clients)");
    w_init(&w, 1, 0);
    w_run(&w, 40);
    w.home_air = 1;
    w.busy = NET_BUSY_UPDATE;
    w_run(&w, 300);
    CHECK(w.st.connected && w.ap_on, "access point taken down during update");
    w.busy = 0;
    w_run(&w, 2);
    CHECK(!w.ap_on, "access point not taken down after the operation");
}

static void sc_retry(void)
{
    SC("retry: a failed attempt does not shorten the 30 s pause (client on access point); connection loss — retry after 8 s");
    struct net_state st;
    net_init(&st, 0);
    st.retry_us = S_(100);
    net_ev_down(&st, S_(80));
    CHECK(st.retry_us == S_(100), "pause shortened: %lld", (long long)st.retry_us);
    net_ev_up(&st, S_(90));
    net_ev_down(&st, S_(200));
    CHECK(st.lost_us == S_(200) && st.retry_us == S_(208), "after loss: lost %lld retry %lld", (long long)st.lost_us, (long long)st.retry_us);
    net_ev_down(&st, S_(205));
    CHECK(st.lost_us == S_(200), "a failed attempt reset the count");
}

// Random walk: air, clients, operations, commands. Properties at every step.
static void sc_random(void)
{
    SC("random walk: properties S3–S7 at every step");
    srand(12345);
    for (int run = 0; run < 400; run++) {
        struct world w;
        w_init(&w, rand() % 4 != 0, rand() % 2);
        w.ap_ok = rand() % 10 != 0;
        if (!w.ap_ok) w.ap_on = 0;
        int seen_since_epoch = 0;
        for (int step = 0; step < 3000; step++) {
            int r = rand() % 1000;
            if (r < 8) w.home_air = !w.home_air;
            else if (r < 12) w.temp_air = !w.temp_air;
            else if (r < 16) w.clients = rand() % 3;
            else if (r < 20) w.busy = rand() % 2 ? 0 : 1u << (rand() % 3);
            else if (r < 22 && !w.busy) { net_target(&w.st, w.now, 1); w.pending_up = 1; }
            else if (r < 23 && !w.busy) { w.home_set = rand() % 3 != 0; net_home_changed(&w.st, w.now); w.pending_up = 1; seen_since_epoch = 0; }
            struct net_state before = w.st;
            int ap_before = w.ap_on, gh = w.go_home_n;
            w_step(&w);
            if (w.st.connected && !w.st.temp) seen_since_epoch = 1;
            CHECK(w.st.home_seen == seen_since_epoch || w.st.temp, "home_seen %d, by model %d", w.st.home_seen, seen_since_epoch);
            if (!ap_before && w.ap_on) {   // access point brought up in this step
                CHECK(w.ap_ok, "S6: access point with ap_ok = 0");
                CHECK(!before.temp, "access point with target \"temporary\"");
                CHECK(!w.home_set || (!before.home_seen && w.now - before.epoch_us >= S_(NET_AP_AFTER_S)),
                      "S3/R-32: access point with home that was online (seen %d) or earlier than 30 s (%lld)", before.home_seen,
                      (long long)(w.now - before.epoch_us));
            }
            if (ap_before && !w.ap_on) CHECK(!w.busy && (!w.clients), "S4/S7: access point taken down during operation 0x%x or with client %d", w.busy, w.clients);
            if (w.go_home_n != gh) CHECK(!w.busy && before.temp, "S7: return home during operation 0x%x", w.busy);
        }
    }
}

int main(void)
{
    sc_boot_no_home();
    sc_boot_home_ok_then_lost();
    sc_lost_with_ap_up();
    sc_unset();
    sc_home_changed();
    sc_temp();
    sc_busy();
    sc_retry();
    sc_random();
    printf("%s: scenarios %d, checks %d, failures %d\n", g_fails ? "FAIL" : "NET OK", g_sc, g_checks, g_fails);
    return g_fails ? 1 : 0;
}
