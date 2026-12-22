// M1-B: ESP module network (ESP module spec 2.14 §2, S1–S8) — the "access point / wait / connect" decision as pure functions
// without ESP-IDF and without pins. Built into the firmware (main.c includes net_logic.c) and on the PC (test/test_net_logic.c).
//
// Rules (spec §2; timings and the behaviour with a client on the access point — chosen by the M1-B author, S3-O2):
//  S1  one network is stored — the home one (NVS "wifi": ssid/pass); the 0.13.12 second network (ssid2/pass2/pref) is not read.
//  S2  after startup the target is the home network; connection lost — reconnect to the same network every NET_RETRY_S.
//  S3  own access point — only if the home network is not configured or unreachable for NET_AP_AFTER_S from the start of the countdown (ESP module startup;
//      the countdown restarts when the home network is set or forgotten by a command). If the home network was online since the start of the countdown and
//      then disappeared — do not bring up the access point, wait (R-32). There is no ESP module restart for lack of network.
//  S4  while the access point is up — connecting to the home network continues (retry NET_RETRY_S, with a client on the access point NET_RETRY_AP_S:
//      an attempt scans the air and disturbs the client). Access point not needed (home network found, or a temporary network is in use) — the access point
//      is taken down when it has no clients; if the ESP module is already online — NET_AP_OFF_S after connecting.
//  S5  temporary network — only by command, in RAM; an ESP module restart (and sleep with the device off — also a restart)
//      returns to S2. Temporary network lost for NET_TEMP_LOST_S — the target is the home network again (access point — per S3).
//  S6  an access point without a password is never brought up (ap_ok = 0 — no access point).
//  S7  while a protected operation is in progress (install, ESP module update, FPGA design load) — no network change: commands get
//      "busy", the automatic return home and access point teardown are postponed (connecting to the same target is not postponed).
//  S8  no scheduled search for "own" network, no pauses, no "silence".
#pragma once
#include <stdint.h>

#define NET_AP_AFTER_S   30   // S3: 30 s — as in 0.13.11 (T-062), later than the band rollback (25 s) and the HT40 mode (12 s)
#define NET_AP_OFF_S     60   // S4: online this long and nobody on the access point — take the access point down (as in 0.13.11)
#define NET_RETRY_S       8   // pause between connection attempts (since 0.2.0)
#define NET_RETRY_AP_S   30   // the same, while a client is connected to the access point (since 0.2.0)
#define NET_TEMP_LOST_S  60   // no temporary network for this long — target is the home network again (more than the band rollback 25 s + connecting)
// The "install in progress" flag (spec 2.16 §6.2): set and cleared only by the PC; does not clear by itself; lives only in memory
// (net_init at ESP module startup — cleared; NVS is not written). No time limit (M1-S; the M1-B branch had 300 s).

enum { NET_MODE_NONE = 0, NET_MODE_HOME = 1, NET_MODE_AP = 2, NET_MODE_TEMP = 3 };   // DSC1 word 7, /api/status net.mode
enum { NET_BUSY_UPDATE = 1, NET_BUSY_FPGA = 2, NET_BUSY_INSTALL = 4 };              // protected operations (S7)
enum { NET_A_CONNECT = 1, NET_A_GO_HOME = 2, NET_A_AP_ON = 4, NET_A_AP_OFF = 8 };   // actions of the supervision step

struct net_state {
    int temp;                 // target — temporary network
    int connected;            // has an address (driver event)
    int home_seen;            // the home network was online since the start of the countdown
    int64_t epoch_us;         // start of the S3 countdown: ESP module startup; home network set or forgotten by a command
    int64_t lost_us;          // no connection since this moment (or since the start of an attempt at a new target)
    int64_t up_us;            // connection came up
    int64_t retry_us;         // next connection attempt not earlier than
    int install;              // "install in progress" flag (spec §6.2): 1 — set by the PC; only a PC command or ESP module startup clears it
    uint32_t ap_ups, temp_back, refused;   // counters: access point brought up; return home from temporary; "busy" refusals
};

struct net_in {
    int64_t now_us;
    int home_set;             // home network set (NVS)
    int ap_on;                // own access point is up
    int ap_ok;                // access point with a password configured and verified at startup (S6); 0 — access point is not brought up
    int ap_clients;           // clients on the access point
    unsigned busy;            // NET_BUSY_* (net_busy)
};

void net_init(struct net_state *st, int64_t now_us);                 // ESP module startup: target — home network, S3 countdown from zero
void net_target(struct net_state *st, int64_t now_us, int temp);     // new target (command, return home); the caller connects
void net_home_changed(struct net_state *st, int64_t now_us);          // home network set or forgotten: target — it, S3 countdown restarts
void net_ev_up(struct net_state *st, int64_t now_us);                 // address obtained
void net_ev_down(struct net_state *st, int64_t now_us);               // connection lost or attempt failed
int  net_decide(struct net_state *st, const struct net_in *in);       // supervision step → set of NET_A_*
int  net_ap_needed(const struct net_state *st, const struct net_in *in);
unsigned net_busy(const struct net_state *st, int update_busy, int fpga_busy);   // NET_BUSY_*
int  net_cmd_allowed(struct net_state *st, unsigned busy);            // network change command: 1 — allowed, 0 — "busy" (counts refused)
void net_install(struct net_state *st, int on);                       // install flag: set (1) or clear (0) — PC command
int  net_mode(const struct net_state *st, int ap_on, int home_set);   // NET_MODE_* (NONE — no home network and no access point)
const char *net_busy_name(unsigned busy);                             // "update" / "fpga" / "install" / ""
