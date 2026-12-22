# C1 test app (also used for the base FPGA design bring-up)

App folder `C1TEST` for the mcpscope loader 2.3.2, built from the core `fw/core` for the new FPGA–CPU exchange.
Builds and gate records — `mcpscope/ref/c1/b/`.

| what | where |
|---|---|
| copy of the core (checksums of the original — `ORIGIN.sha256`); changed `fpga_bus.c/.h`, `fpga_cmds.c`, `esp_link.c`, `core.c`, `power.c`, `touch.c`, `fpga_csi.c`; new `c1_cmds.c/.h`, `c1_family.h`, `c1_stubs.c` | `core/` |
| the app (screen, main loop) | `apps/c1test/main.c` |
| not built (modes of the old core, clock chip) | `SKIP` |
| build from scratch (in place, toolchain `~/opt/arm-gnu-toolchain-14.2.rel1-…`, temporary folder `~/dpos-data/scratch/build/`) + folder packaging | `python3 build.py --out FOLDER` |
| port E rule test with the loader check tool | `python3 check/porte_run.py` |
| pin gate (rebuild, port E, pincheck, manual resolution) | `python3 check/gate_c1.py --folder FOLDER/C1TEST --out FOLDER2 --manual mcpscope/ref/c1/b/pio_manual.txt` |
| install (later, with explicit consent) | `tools/l3/installer.py install --name C1TEST --src mcpscope/ref/c1/b/build/C1TEST …` |
| base design: build with the BASE FPGA design (number taken from the design's gate record) | `python3 build.py --out FOLDER --design FILE --design-gate RECORD.json` |
| base design: gate of the same build | `python3 check/gate_c1.py --folder FOLDER/C1TEST --out FOLDER2 --design FILE --design-gate RECORD.json --manual …` (resolution — `mcpscope/ref/f1/b/mk_manual.py` from the output without resolution, then checked by eye) |
| the same before the design review — from the author's "pass-author" record (to the device only after the "pass" record and a rebuild without the flag; checksums identical) | `… --design-gate-author` for `build.py` and `gate_c1.py`; integration builds and gates — `mcpscope/ref/f1/int/`, `mcpscope/ref/f11/int/` (design `b44b46d2…a915`) |
| base design: port E test — fast write | `python3 check/porte_run.py --target fast` (only STROBE expected) |

Base-design build: BASE family row (`c1_family.h`, flag `C1_BASE_BUILD`), `c1_writable` from the capability
table, TB_SET/TB_GET (ADC clock, "clock start" bit), BUS_TEST = fast write 0x0020…0x0025, generator
0x0900 = 0/1, "0x01 test" and "Power off" on screen, "Loader"/REBOOT — only with the stock design. Builds and gates —
`mcpscope/ref/f1/b/`.

Tests (whole C1): `.venv/bin/python -m pytest -q mcpscope/tools/c1/app/tests mcpscope/tools/c1/scen/tests --basetemp <folder>`;
rebuild twice (and compare with the saved checksums) — the same test with `C1_REBUILD=1`.
