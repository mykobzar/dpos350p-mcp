# Glossary

For every reader: the terms used in this documentation, one meaning each.

| Term | Meaning |
|---|---|
| **Access point (`DPOS-ESP-XXXX`)** | the ESP module's own WPA2 network for setup, raised only when the home network is not set or not seen for 30 s after start-up; address `192.168.4.1`. See [04-esp32/6-wifi-setup.md](../04-esp32/6-wifi-setup.md) |
| **Admit (`FPGA_ARM`)** | the step in which an app accepts the loaded FPGA design after identifying it; an app writes registers only of an admitted design of its own family. Any other design is read-only |
| **Admitted design family** | the set of FPGA designs an app's core may write to (for the scope app: the designs listed in `core/c1_family.h`) |
| **App** | a bare-metal program for the CPU in its own folder `/apps/<NAME>/`; it replaces the stock firmware while it runs and is left by a reboot or power-off |
| **App region** | the DRAM range an app may occupy: `0x43800000`–`0x43FF0000` (code, data, BSS, stacks, heap) |
| **App states (whole / unfinished / damaged)** | how the loader classifies an app folder: *whole* can start; *unfinished* (no `APP.INF`, for example an interrupted install) and *damaged* (bad `APP.INF`, missing file, wrong sum) are shown as dimmed tiles and cannot start |
| **APP.BIN / APP.INF** | the program and the text description of an app folder |
| **Autorange** | RADIO's automatic choice of the CH2 V/div range from raw snapshots, so that no lane clips |
| **Band III** | the VHF band 174–240 MHz used by DAB+; its channels are called blocks (5A … 13F) |
| **BASE** | the test FPGA design kind (USERCODE `0xF1xx`); also the common modules every design of this stack shares (`mcb_*`) |
| **BLER** | block error rate of the RDS data, in percent |
| **Boot-info block (`DBI1`)** | the 512-byte block `DBI1` at `0x43700000` that the loader fills for an app before the jump: start reason, loaded FPGA design, calibration, SID, screen buffer. Field list: [08-develop/app-runtime.md](../08-develop/app-runtime.md) |
| **BT0** | the stock first-stage boot code at the start of the SPI NOR |
| **Build string** | the loader's build identifier, `mcpscope-ldr71` for 3.1.0 (`mcpscope-ldr70` for 3.0.0); shown by the PC tool's `info` and compared by `--expect-version` |
| **C/N** | carrier-to-noise ratio of a received station, in dB |
| **C1TEST** | the folder name of the scope app |
| **CAL file** | `/apps/<NAME>/CAL/<SID>_<build>.cal` — calibration of this device for one FPGA build: 64-byte header, typed sections, CRC-32 (which is also its ID) |
| **Capability table** | the table every FPGA design of this stack reports about itself: kind, frame depth, trigger kinds, which blocks exist. The app and the PC read it instead of assuming features |
| **Choke** | a small inductor from the CH2 centre conductor to ground; for RADIO it removes mains hum picked up by the antenna on the 1 MΩ input |
| **CIC** | cascaded integrator-comb filter: the decimating filter stages of the RADIO design's DDC |
| **Code-density error** | a per-lane ADC quality figure: the spread of the width of each output code relative to a reference capture. Lower is better |
| **Core** | the bare-metal library every app links (`mcpscope/tools/c1/app/core/`): start-up, screen, touch, battery, PC links, FPGA access |
| **CSI port** | the CPU's camera interface (CSI1); the FPGA sends samples through it into CPU memory by DMA |
| **DDC** | digital down-converter in the RADIO design: NCO, mixer and CIC filters that turn the sampled RF into IQ samples |
| **Design kind** | the name of a design in `APP.INF` (`design.<KIND>=…`, for example `FAST`, `RADIO`) and the kind number a design reports (BASE, FAST, RADIO, STREAM) |
| **DLS / DL Plus / MOT slideshow** | DAB+ extras: scrolling text, its tagged parts (ARTIST, TITLE), and pictures sent with a service |
| **Doubtful frame** | a series frame with a bad header, a FIFO flag or a gap. It is marked, never dropped silently |
| **`DPOS_ROLLOUT_OK`** | environment variable that must be `1` before any PC tool writes to the device; without it the tools only check or show their plan |
| **DPS2 block** | a data block on the wire and in files: 32-byte header (`DPS2`, stream, kind, coding, bits, number, first sample, count, length, CRC-32) followed by the data |
| **Empty-battery rule** | an app or the loader powers the device off by itself when the battery level is 0 for 60 s (not in the first 2 minutes after start; the loader also requires that no PC is connected or asking) |
| **ENOB / SFDR** | effective number of bits / spurious-free dynamic range (dB), computed per lane from a sine capture |
| **Ensemble / service** | a DAB+ multiplex on one block (for example 7B) and one programme inside it |
| **ESP module** | a XIAO ESP32-C5 board fitted inside the case: Wi-Fi, FPGA design loading over JTAG, power key, fan |
| **FAST** | the FPGA design kind that captures full-rate frames into FPGA memory and sends them to the CPU (released build `0xF2FA`) |
| **FCLK / PCLK / SCLK** | FPGA clocks: FCLK = ADC clock × 5; PCLK = FCLK / 4 (one lane); SCLK = FCLK / 8 (one 16-sample word) |
| **FEL** | the Allwinner boot-ROM USB recovery mode; started from the app Service while the loader works, otherwise it needs the case open |
| **FPG file** | an FPGA design file in an app folder, named by its USERCODE, for example `FPGA/0000F2FA.FPG` |
| **FPGA design** | a configuration for the GW1N-9 FPGA; the stock design lives in the FPGA's own flash, app designs are loaded into its SRAM |
| **Frame** | one capture stored in FPGA memory (up to 3 072 words × 16 samples in `0xF2FA`), sent to the CPU with a 16-byte header |
| **Front buffer** | the stock firmware's LCD frame buffer at `0x41FB8FE8` (1022 × 600, RGB565); a screenshot is a memory read of it |
| **GET_CAPS** | the protocol command in which the app describes itself as JSON: design, modes, commands with parameters. The PC builds its tools from it |
| **ICON.A4 / ABOUT.TXT / ICON.565** | files of an app folder for the menu: the 96 × 96 icon and the description of loader 3.0.0; the 48 × 48 icon of 2.6.0 and older |
| **"i" panel** | the description of a menu item, opened with the `i` corner of its tile |
| **Interleaving image** | a false copy of a strong signal at `k·fs/4 ± f`, caused by small delay and gain differences between the interleaved ADC lanes |
| **Internal disk** | the 128 MB managed NAND with a FAT16 file system; the disk the stock "USB connect" mode shows to the PC |
| **Inverted chip select** | the ESP module listens on the CPU's SPI bus while the NOR chip select is **high**, so the SPI NOR ignores the frames meant for the module |
| **IQ frame** | one block of down-converted samples the RADIO design sends to the CPU: 16-byte header and 1 532 IQ samples |
| **Lane** | one of the 8 ADC data buses. Samples of one channel are interleaved over the lanes; each lane has its own zero, gain and timing |
| **Lane receive settings** | per-lane clock edge, early-sample select and delay steps of the FPGA's ADC receivers for one sample rate; found by `RXCAL` |
| **Lane-delay calibration** | RADIO's adjustment of the lane clock delays from the antenna signal, to weaken interleaving images; kept in RAM only |
| **LANECAL** | scope app command that measures zero and gain per lane (needs the generator on CH1) |
| **Loader** | `/DPOSMCP.BIN`: the menu program started by stage 0 |
| **Manual file** | the text file given to the app pin check with `--manual`; it explains every port write whose value the listing does not show. It is bound to one listing by its sha256 |
| **MCP** | Model Context Protocol: a standard way for AI agents to call tools. The MCP server exposes the scope as tools |
| **Missing code** | an ADC output code that never appears on a lane in a sine test |
| **NCO** | numerically controlled oscillator: the digital local oscillator of the DDC |
| **Pass record** | another name for the pin-check record |
| **Pin check (gate)** | the check every FPGA design, CPU program and ESP firmware passes before it goes to the device: pin names, directions, drive and bus rules against the reference. The tools call it "gate" |
| **Pin-check record (`gate_pins.json`)** | a JSON file with the sha256 of a build and `"pins_gate": "pass"`. Installers and app builds refuse an FPGA design or an ESP firmware image without one |
| **Power-button key** | the transistor switch in parallel with the power button, driven by the ESP module; it holds the power on while the FPGA is reloaded |
| **RADIO** | the FM/RDS and DAB+ receiver app with its own FPGA design (`0xF603`) |
| **RDS / PI / PS / RT+ / AF / CT** | FM Radio Data System and its fields: programme identification, station name, tagged RadioText, alternative frequencies, clock time |
| **Receive window** | the range of receiver delay settings in which a lane is read without errors; `RXCAL` finds it and stores the resulting setting |
| **Release rule** | the condition under which the ESP module lets go of the power-button key: JTAG shows the new design itself holding the power on. See [04-esp32/4-power-key-fan.md](../04-esp32/4-power-key-fan.md) |
| **Reply window (MISO)** | the only time the ESP module drives the shared SPI MISO line: after a request frame, for at most 20 ms, while the NOR is not selected |
| **Rollback folder** | a folder on the PC (`--rollback-dir`, an absolute path) where the tools save every file before they replace or delete it on the device |
| **RXCAL** | scope app command that finds the receive delay window of each lane at a given sample rate and stores it in the CAL file |
| **Scope app** | the app `C1TEST` with the FAST design: an oscilloscope driven from a PC or an AI agent |
| **Series** | many frames captured in a row into CPU memory (up to 1 024), uploaded to the PC afterwards |
| **Service** | the app `SERVICE`: checks, flash backup, calibration save and restore, recovery mode. See [03-loader/service.md](../03-loader/service.md) |
| **SID** | the CPU's unique serial number; calibration files are bound to it |
| **SKIP list** | `mcpscope/tools/c1/app/SKIP`: the core source files that are left out of an app build |
| **SPI NOR** | the 2 MB flash chip with the boot code, the stock updater, the stock firmware and this unit's calibration |
| **Stage 0** | the small addition inside the stock firmware (484 bytes of code in a 4 KB gap) that starts the loader, or stays in the stock firmware on touch |
| **Stage-0 emulation** | the test `host/tests/test_stage0_emu.py`, which runs the patched `.iso` and stage 0 in an ARM emulator; it must pass on the exact file before that file is flashed. `tools/make_stage0_iso.py` makes the file and runs the test on it in one command |
| **Standard** | the loader menu item that runs the unchanged stock oscilloscope |
| **Stock firmware** | FNIRSI's own firmware of the device (version 2025-06-19) |
| **Stock updater** | FNIRSI's updater in the SPI NOR; it writes an `.iso` from the disk root into the NOR |
| **STREAM** | FPGA design kind for continuous streaming (not there) |
| **Test plugin (dummy)** | the small program `patch/plugin/dummy.c` that the stage-0 emulation loads in place of the loader; never copied to the device |
| **Test unit** | the one DPOS350P on which everything in this documentation was verified |
| **Trial boot / confirmation** | a new ESP module firmware first runs on trial; if the installer does not confirm it within 5 minutes, the module returns to the previous firmware |
| **UNMUTE** | the RADIO screen button that turns the audio output on; only a touch on the device can do it |
| **`UPD_WIFI_APPLY`** | build flag of the ESP module firmware; 1 (default) allows applying a module update over Wi-Fi without the on-screen question while the CPU is silent |
| **"USB connect"** | the stock firmware's mode (System menu) that shows the internal disk to a PC as a USB disk |
| **USERCODE** | the 32-bit build number stored in an FPGA design and readable over JTAG; this stack uses `0x0000Fkxx` (k = kind) |
