// ESP fan level decision (0.12.3) — a pure function without ESP-IDF: built into the firmware (main.c includes fan_logic.c)
// and on the PC (test/test_fan_logic.c). Rules (2026-11-08):
//  - a stream the ESP itself sends over Wi-Fi (wtest: its own pattern or SPI → UDP/TCP) and boost allowed → not below FAN_STREAM_PCT;
//    a stream bypassing the ESP (USB) does not get here: input wifi_stream = 0;
//  - chip > FAN_HOT_C → 100 % (also during a stream); back once ≤ FAN_COOL_C has held for FAN_COOL_S;
//  - otherwise — the idle level set by the user (/api/fan pct).
// Sensor not read: overheating neither starts nor clears (cooling waits for readings) — a sensor failure does not lower the speed.
#pragma once
#include <stdint.h>

#define FAN_HOT_C        75   // above — 100 %
#define FAN_COOL_C       65   // cooled down to this ...
#define FAN_COOL_S       30   // ... and held for this many seconds — overheating cleared
#define FAN_STREAM_PCT   75   // while streaming over Wi-Fi

struct fan_state {
    int hot;                  // overheating: 100 % until cooled down
    int cooling;              // cooling countdown running
    int64_t cool_since_us;
};

struct fan_in {
    int wifi_stream;          // the ESP is sending a stream over Wi-Fi now
    int boost;                // boost during a stream allowed (/api/fan?stream=, NVS)
    int temp_ok;              // temperature was read
    float temp_c;
    int64_t now_us;
    int user_pct;             // idle level (20..100)
};

// → fan speed percent (20..100); updates st.
int fan_decide(struct fan_state *st, const struct fan_in *in);
