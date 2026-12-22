// M1-B: ESP module network (per the ESP module spec §2, S1–S8) — rules in net_logic.h. No IDF and no pins.
#include "net_logic.h"

#define NET_US(s) ((int64_t)(s) * 1000000LL)

void net_init(struct net_state *st, int64_t now)
{
    *st = (struct net_state){0};
    st->epoch_us = st->lost_us = now;
    st->retry_us = now + NET_US(NET_RETRY_S);
}

void net_target(struct net_state *st, int64_t now, int temp)
{
    st->temp = temp;
    st->connected = 0;                         // the caller disconnects and connects to the new target
    st->lost_us = now;
    st->retry_us = now + NET_US(NET_RETRY_S);  // the caller starts the first attempt; retry — not earlier
}

void net_home_changed(struct net_state *st, int64_t now)
{
    net_target(st, now, 0);
    st->home_seen = 0;                         // new home network: not found within NET_AP_AFTER_S — access point (spec §9.5 "wrong settings")
    st->epoch_us = now;
}

void net_ev_up(struct net_state *st, int64_t now)
{
    st->connected = 1;
    st->up_us = now;
    if (!st->temp) st->home_seen = 1;
}

void net_ev_down(struct net_state *st, int64_t now)
{
    if (st->connected) st->lost_us = now;      // a failed attempt does not reset the countdown
    st->connected = 0;
    if (st->retry_us < now + NET_US(NET_RETRY_S)) st->retry_us = now + NET_US(NET_RETRY_S);   // do not shorten a long pause
}

int net_ap_needed(const struct net_state *st, const struct net_in *in)
{
    if (st->temp) return 0;                    // temporary network set by a command — no access point needed for setup
    if (!in->home_set) return 1;               // S3: home network not configured
    return !st->home_seen && in->now_us - st->epoch_us >= NET_US(NET_AP_AFTER_S);   // S3: absent since the start of the countdown; was online — wait
}

int net_decide(struct net_state *st, const struct net_in *in)
{
    const int64_t now = in->now_us;
    int out = 0;
    if (st->connected) {
        // S4: access point not needed, no clients, connection holds for NET_AP_OFF_S — take it down (S7: not during a protected operation)
        if (in->ap_on && in->ap_clients == 0 && !in->busy && !net_ap_needed(st, in) && now - st->up_us >= NET_US(NET_AP_OFF_S))
            out |= NET_A_AP_OFF;
        return out;
    }
    if (st->temp && now - st->lost_us >= NET_US(NET_TEMP_LOST_S)) {
        if (in->busy) return 0;                // S7: the network change is postponed; keep waiting on the temporary one
        st->temp_back++;
        return NET_A_GO_HOME;                  // executor: net_target(…, 0) and connecting to the home network
    }
    const int need = net_ap_needed(st, in);
    if (need && !in->ap_on && in->ap_ok) { out |= NET_A_AP_ON; st->ap_ups++; }
    else if (!need && in->ap_on && in->ap_clients == 0 && !in->busy) out |= NET_A_AP_OFF;   // home network was there and disappeared — do not keep the access point
    if ((st->temp || in->home_set) && now >= st->retry_us) {
        st->retry_us = now + NET_US(in->ap_clients ? NET_RETRY_AP_S : NET_RETRY_S);
        out |= NET_A_CONNECT;
    }
    return out;
}

unsigned net_busy(const struct net_state *st, int update_busy, int fpga_busy)
{
    return (update_busy ? NET_BUSY_UPDATE : 0) | (fpga_busy ? NET_BUSY_FPGA : 0) | (st->install ? NET_BUSY_INSTALL : 0);
}

int net_cmd_allowed(struct net_state *st, unsigned busy)
{
    if (!busy) return 1;
    st->refused++;
    return 0;
}

void net_install(struct net_state *st, int on)
{
    st->install = on ? 1 : 0;   // spec 2.16 §6.2: does not clear by itself
}

int net_mode(const struct net_state *st, int ap_on, int home_set)
{
    return st->temp ? NET_MODE_TEMP : ap_on ? NET_MODE_AP : home_set ? NET_MODE_HOME : NET_MODE_NONE;
}

const char *net_busy_name(unsigned busy)
{
    return busy & NET_BUSY_UPDATE ? "update" : busy & NET_BUSY_FPGA ? "fpga" : busy & NET_BUSY_INSTALL ? "install" : "";
}
