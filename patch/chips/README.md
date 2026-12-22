# Chip descriptions for the protocol analyzer

The `*.chip` files are the chip level of the protocol analyzer.
Uploading them to the device is disabled: writing to `/decoders` is not enabled (`dpos_decode_chips_install` answers with a
refusal, the plugin does not write there). The files live on the PC; the device reads `/decoders/chips/` (read only) if the
user copies them there manually; it reads them at app start and on the `DECODE_CHIPS` command. The same parser is used in the
PC tests. A new chip = a new file, no rebuild (except for the C "hooks").

Currently only the I²C bus. Facts (addresses, registers, formulas) come from the datasheets; the chip list is the intersection
of the Tasmota and ESPHome modules; their code is not copied.

## Format

One instruction per line, `#` starts a comment. A file may contain several chips.

| instruction | meaning |
|---|---|
| `chip NAME` | start of a description (the name runs to the end of the line, ≤ 23 characters) |
| `bus i2c` | bus |
| `addr 0x76 0x77` | 7-bit addresses (up to 16) |
| `model reg8` | 8-bit registers: write `[reg, data…]`, read from the pointer, auto-increment |
| `model reg16` | 16-bit registers (INA219, ADS1115): write `[reg]` or `[reg, hi, lo]`, read 2 bytes of the selected register; in expressions `reg(n)` / `sreg(n)` |
| `model cmd` | a write is a command, a read is the reply from offset zero (SHT3x, AHT20, BH1750) |
| `model raw` | port: the last written byte is offset 0, the last read byte is 1 (PCF8574) |
| `id REG VAL …` | identification: register REG holds one of the values (any other value — definitely not this chip) |
| `match B0 B1 …` | identification: a write starting with these bytes |
| `uses R …` | hint: registers used with this chip (+1 for each one seen) |
| `hook bme280 \| hd44780 \| ssd1306` | C code: Bosch compensation (`h(0)` T, `h(1)` P, `h(2)` RH), LCD text, OLED picture |
| `field NAME UNIT FMT EXPR` | a quantity: UNIT (`-` — no unit), FMT — 0…3 digits after the point, `hex`, `hms` / `dmy` (three expressions separated by `,`) |
| `enum NAME EXPR : V LABEL …` | enumeration: value → label (no spaces) |

Expressions: numbers (`12`, `0x1F`, `1.5`), `+ - * / %  << >> & | ^ ~ !  == != < > <= >=  c ? a : b`, parentheses; functions
`u8 s8 u16 s16 u16le s16le u24 u32` (image bytes at an offset, most significant first unless `le`), `reg sreg`, `bits(v, lo, n)`,
`u8d(a, default)` (if the byte has not been seen), `bcd(v)`, `pow2(n)`, `h(i)`. Arithmetic is fixed point ×1000 (the device has
no floating point): values below 0.001 cannot be represented, so factors like 0.0025 are written as a fraction: `* 25 / 10000`.

Identification: among the descriptions with this address the one with the most points wins (`id` / `match` / a confirmed hook —
+10, `uses` — +1); on a tie, the first in file order. A byte never seen on the bus gives `-` instead of a value.
