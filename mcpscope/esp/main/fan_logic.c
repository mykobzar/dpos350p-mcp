#include "fan_logic.h"

int fan_decide(struct fan_state *st, const struct fan_in *in)
{
    if (in->temp_ok) {
        if (in->temp_c > FAN_HOT_C) {
            st->hot = 1;
            st->cooling = 0;
        } else if (st->hot && in->temp_c <= FAN_COOL_C) {
            if (!st->cooling) {
                st->cooling = 1;
                st->cool_since_us = in->now_us;
            } else if (in->now_us - st->cool_since_us >= FAN_COOL_S * 1000000LL) {
                st->hot = 0;
                st->cooling = 0;
            }
        } else {
            st->cooling = 0;          // between 65 and 75 °C: restart the countdown
        }
    }
    if (st->hot) return 100;
    int pct = in->user_pct;
    if (in->wifi_stream && in->boost && pct < FAN_STREAM_PCT) pct = FAN_STREAM_PCT;
    if (pct < 20) pct = 20;
    if (pct > 100) pct = 100;
    return pct;
}
