// ESP fan scenarios on the PC: gcc -Wall -Wextra -Werror -I../main test_fan_logic.c ../main/fan_logic.c && ./a.out
// Monitor step 2 s: the first reading <= 65 °C starts cool-down; 30 s after it (16th step) the speed goes down.
#include <stdio.h>
#include "fan_logic.h"

static int fails;
static struct fan_state st;
static struct fan_in in = {.boost = 1, .temp_ok = 1, .temp_c = 50, .user_pct = 40};

// monitor step of 2 s; checks the expected percentage
static void step(const char *what, int expect)
{
    in.now_us += 2000000;
    int p = fan_decide(&st, &in);
    if (p != expect) {
        printf("FAIL %-58s expected %3d, got %3d (t=%.0f s, %.0f °C)\n", what, expect, p, in.now_us / 1e6, in.temp_c);
        fails++;
    }
}
static void run_for(const char *what, int seconds, int expect)
{
    for (int i = 0; i < seconds / 2; i++) step(what, expect);
}
static void reset(void)
{
    st = (struct fan_state){0};
    in = (struct fan_in){.boost = 1, .temp_ok = 1, .temp_c = 50, .user_pct = 40, .now_us = 1000000};
}
#define SC(name) printf("%s\n", name)

int main(void)
{
    SC("1 stream without heating: 40 → 75 → 40");
    reset();
    step("idle", 40);
    in.wifi_stream = 1; run_for("stream", 60, 75);
    in.wifi_stream = 0; step("stream ended, cold → idle at once", 40);

    SC("2 heating during the stream and cooling: 75 → 100 → 75 (stream running)");
    reset();
    in.wifi_stream = 1; step("stream", 75);
    in.temp_c = 75; step("exactly 75 °C — not overheating yet", 75);
    in.temp_c = 76; step(">75 → 100", 100);
    in.temp_c = 70; run_for("cooling, but > 65", 60, 100);
    in.temp_c = 65; run_for("≤ 65 for less than 30 s", 30, 100);
    step("≤ 65 holds for 30 s → back to 75", 75);
    run_for("stream continues", 20, 75);

    SC("3 a temperature jump during the cool-down count resets the count");
    reset();
    in.wifi_stream = 1; in.temp_c = 80; step("overheat", 100);
    in.temp_c = 60; run_for("cool-down 20 s", 20, 100);
    in.temp_c = 68; step("above 65 — count reset", 100);
    in.temp_c = 60; run_for("new count < 30 s", 30, 100);
    step("30 s → 75", 75);

    SC("4 end of stream with a hot chip: 100 holds until cooled → idle");
    reset();
    in.wifi_stream = 1; in.temp_c = 78; step("overheat in stream", 100);
    in.wifi_stream = 0; in.temp_c = 70; run_for("stream ended (error/stop/sec), still hot", 20, 100);
    in.temp_c = 64; run_for("cooling < 30 s", 30, 100);
    step("cooled → idle level", 40);

    SC("5 end of stream with a cold chip → idle at once");
    reset();
    in.wifi_stream = 1; in.temp_c = 55; run_for("stream", 10, 75);
    in.wifi_stream = 0; step("end of stream", 40);

    SC("6 stream restart during cool-down: 100 until cooled → 75 → idle");
    reset();
    in.wifi_stream = 1; in.temp_c = 80; step("overheat", 100);
    in.wifi_stream = 0; in.temp_c = 60; run_for("stream ended, cooling 10 s", 10, 100);
    in.wifi_stream = 1; run_for("stream again, count running", 20, 100);
    step("30 s of cool-down → 75 (stream)", 75);
    in.wifi_stream = 0; step("stream ended → idle", 40);

    SC("7 manual level during the stream");
    reset();
    in.wifi_stream = 1; step("stream", 75);
    in.user_pct = 90; step("user 90 > 75 → 90", 90);
    in.user_pct = 30; step("user 30 < 75 → 75 during the stream", 75);
    in.wifi_stream = 0; step("end of stream → 30", 30);
    in.user_pct = 100; step("user 100", 100);
    in.user_pct = 10; step("no lower than 20", 20);

    SC("8 stream=0: the stream does not raise, overheating raises and lowers");
    reset();
    in.boost = 0; in.wifi_stream = 1; run_for("stream without boost", 10, 40);
    in.temp_c = 77; step("overheat → 100", 100);
    in.temp_c = 60; run_for("cooling", 30, 100);
    step("cooled → 40", 40);
    in.boost = 1; step("stream=1 during the stream → 75", 75);

    SC("9 stream bypassing the ESP (USB): wifi_stream = 0 → idle");
    reset();
    run_for("USB stream", 10, 40);

    SC("10 sensor unreadable: overheat is not cleared without readings");
    reset();
    in.temp_c = 80; step("overheat", 100);
    in.temp_ok = 0; run_for("sensor silent for 60 s", 60, 100);
    in.temp_ok = 1; in.temp_c = 60; run_for("readings returned", 30, 100);
    step("30 s → idle", 40);

    printf(fails ? "FAILURES: %d\n" : "all scenarios passed\n", fails);
    return fails != 0;
}
