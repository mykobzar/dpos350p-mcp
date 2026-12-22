// ESP pins to the device. After startup all lines to the device are inputs.
// Two boards: XIAO ESP32-C5 (main, external antenna + Zigbee) and ESP32-S3 Super Mini HW-747 (debugging).
#pragma once

#if defined(CONFIG_IDF_TARGET_ESP32C5)
// XIAO ESP32-C5 (Seeed schematic V1.1, ESP32-C5 datasheet v0.5; 2026-11-05).
// D6 (GPIO11, U0TXD) is free: the ROM log is on it at startup. MTMS, EN, BOOT are unused; MTDI — power button switch.
#define PIN_TCK    5   // back pad MTDO, 4.7 kOhm to the neighbouring GND pad
#define PIN_TMS    4   // back pad MTCK, 10 kOhm to the neighbouring 3V3 pad
#define PIN_TDI   25   // D2
#define PIN_TDO    1   // D0
#define PIN_RESET  0   // D1 — only pull down to ground
#define PIN_CS    12   // D7 — direct, no resistor
#define PIN_CLK    8   // D8
#define PIN_MISO   9   // D9
#define PIN_MOSI  10   // D10
#define PIN_FAN    7   // D3; MOSFET gate via 100 Ohm, 100 kOhm gate → 3V3: with no control the fan spins
#define PIN_SDA   23   // D4, stage E6
#define PIN_SCL   24   // D5, stage E6
#define PIN_BTN    3   // back pad MTDI: gate of the AO3400A switch on the power button (100 Ohm; 100 kOhm gate → ground), 1 = pressed

#else
// ESP32-S3 Super Mini HW-747 (continuity check 2026-10-30).
#define PIN_RESET  1
#define PIN_CS    10
#define PIN_MOSI  11
#define PIN_CLK   12
#define PIN_MISO  13
#define PIN_TCK    4
#define PIN_TMS    5
#define PIN_TDI    6
#define PIN_TDO    7
#define PIN_FAN    2
#define PIN_SDA    8
#define PIN_SCL    9
#endif
