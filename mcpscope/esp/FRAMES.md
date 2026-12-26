# Frames 9, 10, 11 of the processor — ESP channel and the module's HTTP update (stage M0)

Layout 1.7 · 2026-12-25 (first setup in one pass, the user chooses the protection: `DSC1` flags 10, 11, rules of `op` 2 and 4, HTTP of the first setup — §4, §5; no byte of a frame changed) · 1.6 · 2026-12-25 (T8: frame 11 `op` 4, 5 and flags 7–9 of the `DSC1` reply — §4, §5; bytes of the existing operations unchanged) · 1.5 · 2026-11-27 · task M0-B, merge M0-S (branch `mcpscope/M0-b`); 1.3 — M0.2-A (frame 10 `op` 5, reply window deadline); 1.5 — merge M1-S (firmware 0.15.0) of the two 1.4 edits from branches M1-A (frame 10 `op` 6 "release the key", field `key_ms` of frame 8, key HTTP — §2, §5, §7) and M1-B (meaning of word 7 and flags 2, 6 of the `DSC1` reply, network HTTP — §4, §5; bytes unchanged). Basis: ESP specification S3 §2, §4, §5.3, §5.4, §6.2, §9.2, §9.3, §9.5
(S3-O9 — "layout of frames 9–11 in the module cycle, following frames 7 and 8"). Marks: ✅ from the code, 🟡 author's decision (new).
Layout changes after the first commit — in separate commits with an entry in the log at the bottom.

## 0. General (as for frames 7 and 8, `main/spilink.c` `sl_frame`, `main/fpgaspi.c`) ✅

- Frame: `u32 "DSL1" (0x314c5344)`, `u32 seq`, `u32 type`, `u32 len`, `len` data bytes, `u32 CRC-32` of the data
  (`esp_rom_crc32_le(0, data, len)` = plain CRC-32 IEEE, like the loader's `proto_crc32`). All numbers are little-endian.
  `len` is the exact data length; the bus transfer is padded with zeros to a multiple of 32 (`patch/plugin/loader_c4.c:207`).
- A frame with a wrong checksum is dropped silently (counter `bad_crc`), no reply.
- Reply (frames 10, 11): after the frame — a CS boundary, one idle transfer, then the reply read (as frame 8;
  MISO window ≤ 20 ms). The reply starts with the magic and the frame's `seq`, ends with a CRC-32 of bytes from the 4th up to the CRC. Read **≥ 256 bytes**
  (reply 10 — 144 bytes, reply 11 — 72 bytes). If the reply is lost the command may be repeated: all operations are repeatable (below).
- **Reply window deadline (1.3, M0.2, findings #89, #106; S8 §5.3.3 item 4).** The MISO window opens only if no more than
  **1 000 ms** passed from the end of the request frame transfer (driver end-of-transfer callback) to enabling the output; otherwise the frame
  is processed as usual but there is no reply (counter `win_late` in `/api/spi/stat` → `fpga_guard`). This way the loader, which after 3 000 + 25 ms
  without a valid reply considers the line free, never meets the module's window, even with a frame queue in the driver. The rule is common for all
  frame types with a reply (1, 2, 5, 8, 10, 11). The processor reads the reply 0.4…2 ms after the frame — the deadline does not interfere.
- Frame 9 has no reply (like frame 7); the processor learns the receive result with frame 10 "state" (`rx_next`).
- **Pause while erasing the module's flash.** Before writing a piece the module erases the needed 4 KB sectors — **each as a separate
  operation** (M0-S, repeat of review M0-A S-3: `upd_logic.c upd_piece`, `upd_esp.c upd_port_ota_erase`), then writes the piece; the pause is
  no longer than erasing one sector (tens of ms 🟡, not measured on the module). "Apply" and "confirm" write `otadata`. During
  each operation the module does not process frames and there may be no reply — the processor repeats "state" (S3 §4,
  "Obligations"). If the write lock is not taken (an FPGA configuration load is running, the MISO reply window did not close within 50 ms) the piece is not accepted,
  already erased sectors are remembered: the processor sends the piece again from `rx_next`.
- Any valid frame clears the "processor not answering" condition (§3 below): types 1, 2, 3, 5, 7, 8, 9, 10, 11 — with a correct CRC-32;
  types 4 and 6 (stream, no frame checksum) — with a correct `DSL1` magic and length (1.1).

## 1. Frame 9 — image piece

| offset | type | field |
|---|---|---|
| 0 | u32 | `total` — length of the whole image (as in "start") |
| 4 | u32 | `offset` — offset of the piece in the image |
| 8 | u32 | `crc_total` — CRC-32 of the whole image (as in "start") |
| 12 | … | piece data, `len − 12` bytes (1 … 8 160; 4 064 recommended, like frame 7) |

Receive rules (🟡):
- a piece is accepted only if a receive is running (after "start"), `total` and `crc_total` match "start"
  and `offset == rx_next`; otherwise it is dropped without changing the state and counted:
  `offset < rx_next` — repeat (`dup`), `offset > rx_next` — skip (`gap`), other `total`/`crc_total` or going past `total` —
  foreign (`foreign`). The processor resends from `rx_next` taken from "state";
- **the first piece (`offset = 0`) must be at least 112 bytes**: before erasing, it is used to check the image header (magic `0xE9`),
  the chip code (`chip_id`, bytes 12–13 = `0x0017` ESP32-C5), the description magic `0xABCD5432` (byte 32), the project name `dposesp`
  (bytes 80–111) and the version (bytes 48–79) — it must match the version from "start" if that is not empty. On a mismatch — refusal
  (`CHIP` / `IMAGE`), the second partition is not touched;
- last piece (`rx_next == total`): the CRC-32 of what was received is compared with `crc_total` (mismatch — `CRC`, image dropped,
  partition not selected); then the image is checked by the library (`esp_ota_end`, failed — `VERIFY`). If everything matches the state is
  `READY` "image received, waiting to be applied". **The image is not applied** (S3 §9.3 step 4);
- probe (flag `PROBE` in "start"): pieces only go through the CRC-32 check in the module's memory, nothing is written to flash
  (S3 §9.3, rule (b)); there is no header check; result — `PROBE_OK`.

## 2. Frame 10 — update commands

Request:

| offset | type | field |
|---|---|---|
| 0 | u32 | `op`: 0 — state, 1 — start, 2 — apply, 3 — confirm, 4 — cancel, 5 — module restart (since 0.14.3), 6 — release the power-button key (1.5, M1-A) |
| 4 | u32 | `len` — image length (start, apply) |
| 8 | u32 | `crc` — image CRC-32 (start, apply) |
| 12 | u32 | `flags` (start): bit 0 — `PROBE` (path check without writing to flash, `len` ≤ 65 536) |
| 16 | char[32] | `version` (start): version of the new image, zero-terminated string; empty — no check against the header |

Frame `len` ≥ 16 (for "start" with a version — 48). Shorter than 16 — read as "state".

Operations (🟡):

| op | what it does | refusals (`result`) | repeat |
|---|---|---|---|
| 0 state | nothing | — | yes |
| 1 start | opens a receive: `len`, `crc`, `version`, source = processor. A previously received but not applied image is dropped | `TRIAL` — the running firmware is on trial: receiving into flash is forbidden (S3 §9.3; a probe is allowed); `SAME` — `len` and `crc` equal the running firmware ("already installed"); `SIZE` — 0 or larger than the partition (3 MB) / probe limit; `BUSY_OTHER` — an HTTP receive is running; `BUSY_FPGA` — an FPGA configuration load is running | "start" with the same `len`, `crc`, `flags`, `version` during or after a receive **does not reset** the receive: continue from `rx_next` |
| 2 apply | `len` and `crc` — those shown on the screen; if they match the received image (`READY`) it selects the second partition for boot and restarts the module into the new firmware "on trial" (the restart waits for the end of the configuration load, as in 0.13.11) | `STATE` — no received image; `MISMATCH` — wrong `len`/`crc`; `BUSY_FPGA`; `WRITE` — write failed | a repeat after success — `OK` (state `APPLYING`) |
| 3 confirm | the new firmware on trial becomes the main one | `NOTHING` — not on trial; `BUSY_FPGA`; `WRITE` | yes |
| 4 cancel | the receive stops, the received image or probe result is dropped; the boot partition does not change | — | yes |
| 5 restart (1.3, since 0.14.3; S3 §9.2, #85) | frame `len` 16, fields +4…+12 — 0 (not checked by the module). Restart of the module into the same firmware **no earlier than 0.5 s after the reply**: the task waits 100 + 500 ms from frame parsing (the reply window ≤ 20 ms opens after parsing), then — like `restart_later` of 0.13.11: waits for the end of the configuration load, `esp_restart` → the shutdown handler releases the lines. The boot partition does not change | `BUSY_UPDATE` (19) — a receive by frames or HTTP, a probe (`PROBE_RX`), "apply" (`APPLYING`), an image waiting to be applied (`READY`) or firmware on trial; `BUSY_FPGA` (1) — a configuration load is running or the button key is pressed (power may be held only by the key, S3 §5.3); `NO_MEM` (17) — the restart task was not created (no restart); with both busy reasons — 19. `PROBE_OK`, `FAILED`, `IDLE` do not interfere | yes: a repeat before the restart — `OK`, one restart. 0.14.2 and earlier: `BAD_ARG` (15) |
| 6 release key (1.5, M1-A; S3 §5.4 item 4) | frame `len` 16, fields +4…+12 — 0 (not checked by the module). The requester's "release the key" command is an intentional power-off, an exception to rule 5.3 (S3 §5.3): the power-button key is released **unconditionally and at once**, in any state — whether it is pressed as a hold after a failed load, as a press for N ms, or a configuration load is running. It is parsed before the update logic lock (an HTTP piece does not delay it). If the device was held on only by the key press (pin 6 = 0), the device turns off — that is the requester's decision. The module does not restart itself; a restart that was waiting for the key (S3 §5.3) happens no earlier than 0.5 s after the command | — (always `OK`); whether the key was pressed — word 11 of the frame 8 reply before the command, `/api/status` → `key.cmd_released` | yes: a repeat — `OK`. 0.14.3 and earlier: `BAD_ARG` (15), the key is not touched |

Reply `"DSU1"` (0x31555344), 144 bytes, u32 words:

| word | field |
|---|---|
| 0 | magic `DSU1` |
| 1 | frame `seq` |
| 2 | request `op` |
| 3 | `result` of this operation (codes below) |
| 4 | `state`: 0 `IDLE`, 1 `RX` receiving, 2 `READY` image received, waiting to be applied, 3 `APPLYING` applied, restarting, 4 `FAILED`, 5 `PROBE_RX` probe running, 6 `PROBE_OK` probe matched |
| 5 | `rx_next` — how many bytes were received in order |
| 6 | `len` of the current receive |
| 7 | `crc` of the current receive (expected) |
| 8 | `flags`: bit 0 — **on trial** (running firmware not confirmed); 1 — **apply over Wi-Fi allowed** now; 2 — the Wi-Fi exception is in this build (build flag); 3 — processor not answering for ≥ 60 s; 4 — busy with a configuration load; 5 — the current receive is a probe; 6 — the running firmware's checksum is computed (words 9–10 valid); 7 — the SPI channel is listening (channel task started; 1.1) |
| 9 | length of the running firmware |
| 10 | CRC-32 of the running firmware |
| 11 | until automatic rollback, s (0 — not on trial) |
| 12 | seconds since the last valid processor frame (always 0 in a reply to a frame) |
| 13–16 | pieces: accepted / repeats / skips / foreign |
| 17 | `last_err` — reason for entering `FAILED` (code below) |
| 18 | source of the current receive: 0 none, 1 processor, 2 HTTP |
| 19–26 | version of the received image (from the header after the first piece; before it — from "start"), char[32] |
| 27–34 | version of the running firmware, char[32] |
| 35 | CRC-32 of bytes 4 … 139 |

`result` / `last_err` codes: 0 `OK`, 1 `BUSY_FPGA`, 2 `BUSY_OTHER`, 3 `TRIAL`, 4 `SIZE`, 5 `SAME`, 6 `CHIP`, 7 `IMAGE`, 8 `CRC`,
9 `VERIFY`, 10 `WRITE`, 11 `STATE`, 12 `MISMATCH`, 13 `NEED_DEVICE` (apply over HTTP not allowed: waits to be applied on the device),
14 `NOTHING`, 15 `BAD_ARG`, 16 `TIMEOUT` (receive abandoned: 60 s without pieces), 17 `NO_MEM`, 18 `CANCELLED`, 19 `BUSY_UPDATE`.

## 3. "Apply" — who may do it (rule R-14 and the Wi-Fi exception; S3 §9.3)

- Frame 10 "apply" from the processor — always (with `READY`, matching `len` and `crc`, no configuration load running).
- HTTP "apply" — **only as an exception**: build flag `UPD_WIFI_APPLY` = 1 (development builds; default 1,
  final build — `idf.py -D UPD_WIFI_APPLY=0`), the processor is not answering and the module is not busy with a configuration load. Otherwise `409` /
  `NEED_DEVICE`. There is no apply timer.
- "Processor not answering" (1.1, review M0-B S-1): **the SPI channel is listening** (channel task started) and there has been no valid frame
  either in the last 60 s or since the last channel start. While the channel is not started — stopped by a PC command (`/api/spi/stop`),
  the device is off or reset (`/api/reset`), the supervisor does not restart the channel during an HTTP receive — silence does not count: the PC
  cannot create this condition by itself. The supervisor starts the channel no earlier than 20 s after the device is switched on, so "since the module
  start" is covered by this. Any valid frame (§0) clears the condition; the count starts again.

## 4. Frame 11 — settings (S3 §9.5)

Request:

| offset | type | field |
|---|---|---|
| 0 | u32 | `op`: 0 — state, 1 — set the home network, 2 — set the password of the module's own access point, 3 — forget the home network, **4 — set the admin password (1.6), 5 — reset to `NEVER SET UP` (1.6)** |
| 4 | u32 | `ssid_len` (op 1): 1 … 32 |
| 8 | u32 | `pass_len` (op 1: 0 … 64; op 2, 4: 8 … 63) |
| 12 | u8[32] | network name (op 1) |
| 44 | u8[64] | password (op 1, 2, 4) |

Frame `len` for op 1, 2, 4 — ≥ 108. The module wipes the password bytes in the received buffer right after parsing, also when
the request is refused. Op 5: frame `len` 16, fields +4…+12 — 0 (not checked by the module), as op 6 of frame 10.

Rules (🟡): stored in the module's NVS (namespace `wifi`, keys `ssid`, `pass` — the home network, a single one, C1);
the own access point password — namespace `espcfg`, key `ap_pass`. **The network does not change at once**: new values take effect from the
next module start (1.5, M1-B: the access point password from `ap_pass` is taken at start; 1.6: not set or invalid — no access point
in `SET UP`, the published first-setup password in `NEVER SET UP`; nothing comes from the build).
"Forget" erases the keys `ssid`, `pass`. Refusals: `BUSY_UPDATE` — a receive is running, an image is waiting to be applied, or the firmware is on
trial (the network does not change until confirmation, S3 §6.1); `BUSY_FPGA`; `BAD_ARG`; `WRITE`; `STATE` (1.6, below).

**1.6 (T8, S3 §9.5.1) 🟡 — operations by the state the module started in** (the state changes only at the next start; the
requester restarts the module with frame 10 `op` 5):

| `op` | `NEVER SET UP` | `LOCKED` | `SET UP` |
|---|---|---|---|
| 0 state | as before | as before | as before |
| 1 home network | **refused, `STATE`** (it would lead to `LOCKED`) | allowed | as before |
| 2 access-point password | stored (used after the setup) | stored | as before |
| 3 forget the home network | nothing to forget | → `NEVER SET UP` after a restart | as before |
| 4 admin password | → `SET UP` after a restart; **`STATE` if no valid access-point password is stored** (send op 2 first) | the same | changes it |
| 5 reset | nothing left to erase (keys written since the start are erased) | → `NEVER SET UP` after a restart | → `NEVER SET UP` after a restart |

Rules for op 2 and op 4 (`BAD_ARG` otherwise): length 8…63; op 4 — bytes 0x21…0x7E; op 2 — bytes ≥ 0x20 and ≠ 0x7F (as 0.15.0).
**1.7:** the two further refusals of 1.6 ("equal to the published first-setup password", "equal to the other stored password") are
removed — the user chooses (S3 2.20 §9.5.1). **"No password" cannot be chosen by frame 11:** `pass_len` 0 is `BAD_ARG` as before; the
choice exists only over HTTP (`/api/setup`, `/api/passwords`), where it is stored as `espcfg/admin_none` = `yes` (no login) and
`espcfg/ap_none` = `yes` (open access point). Op 2 and op 4 on such a module store the password and then erase the stored choice, so
the password is in force after the restart. For op 4 "an access-point password is stored" also holds when the open access point
was chosen **and a login choice is stored with it** (`ap_none` alone — what a first setup leaves when cut after its first write — is not
enough: `STATE`, send op 2 first).
Admin password — namespace `espcfg`, key `admin_pass`. Op 5 erases, in this order and stopping at the first error (`WRITE`):
`wifi/ssid`, `wifi/pass`, `espcfg/admin_none` (1.7), `espcfg/admin_pass`, `espcfg/ap_pass`, `espcfg/ap_none` (1.7); other keys (`fan/*`) stay. If the storage could not be
initialised at start, op 5 formats the `nvs` partition instead; it is never formatted otherwise. The refusals `BUSY_UPDATE`,
`BUSY_FPGA`, `WRITE` apply to op 4 and 5 as to op 1–3. Module 0.15.x answers `BAD_ARG` to op 4 and 5.
**One settings operation at a time (1.6, task A2).** `op` 1–5 and the HTTP requests `/api/setup`, `/api/passwords`, `/api/wifi`,
`/api/forget` each run whole — reading the stored values, the checks, every write — under one lock that never waits. A frame 11
`op` 1–5 that arrives while an HTTP settings request is in progress gets `BUSY_OTHER` (2) and changes nothing (its password
bytes are wiped all the same); the requester repeats it. `op` 0 is never refused. The other way round the HTTP request gets 409.

Reply `"DSC1"` (0x31435344), 72 bytes, u32 words — **no passwords**:

| word | field |
|---|---|
| 0 | magic `DSC1` |
| 1 | `seq` |
| 2 | `op` |
| 3 | `result` (codes in §2) |
| 4 | `flags`: bit 0 — home network set (in NVS); 1 — own access point password set (in NVS); 2 — the access point comes up with the password from settings (since 1.5; always 0 in M0); 3 — the module is on a network (home or temporary); 4 — own access point is up; 5 — settings changed and take effect after a restart; 6 — **a protected operation is running** (C7: module update, configuration load, install flag from the PC; since 1.5, before 1.5 — "second network set, 0.13.11"); **since 1.6: 7 — a valid admin password is stored (in NVS); 8 — the module started `NEVER SET UP`; 9 — the module started `LOCKED`** (neither 8 nor 9 — `SET UP`; before 1.6 bits 7–9 are 0); **since 1.7: 10 — the choice "no login" is stored (and no valid admin password); 11 — the choice "open access point" is stored (and no valid access-point password)** (before 1.7 bits 10, 11 are 0). A module that is `SET UP` has bit 7 or bit 10 |
| 5 | signal level, dBm (s32; 0 — no connection) |
| 6 | address (IPv4, network byte order): on a network — own address in it; not on a network with the access point up — the access point address (192.168.4.1); otherwise 0 |
| 7 | **network mode** (since 1.5): 0 — none (no home network and no access point), 1 — home (connected or waiting for it), 2 — own access point, 3 — temporary (C5). Before 1.5 — network number of 0.13.11 (1, 2) |
| 8–16 | home network name from NVS, char[36] (zero-terminated string) |
| 17 | CRC-32 of bytes 4 … 67 |

## 5. Module HTTP (the Wi-Fi path)

Since 1.6 (firmware 0.16.0) the control password is the admin password stored in NVS (`espcfg/admin_pass`), user name `admin`;
nothing is compiled in. Which routes exist depends on the start-up state (S3 §9.5.1), decided once at start:

| state | routes |
|---|---|
| `SET UP` | every route of the table below, each with the login (401 without it) — or, since 1.7, with no login at all when the user stored the choice "no login"; `/api/setup`, `/api/setup/scan` — 404 |
| `NEVER SET UP` | only `GET /` (the first-setup page, no login), `GET /api/setup`, `POST /api/setup`, `GET /api/setup/scan` (1.7); every other route — 404 |
| `LOCKED` | none: every request — 404 |

TCP 5350 is opened only in `SET UP`; its first line `DPOSAUTH <admin password>` is checked against the same password as the web login:
the admin password that was stored **when the module started**. A change (`/api/passwords`, frame 11 `op` 4) or a reset (`op` 5) takes
effect for both logins at the same moment — the next start; until then both accept the old password and refuse the new one.
**1.7, a module without a login:** the first line must be `DPOSAUTH` or `DPOSAUTH ` followed by at most 63 bytes 0x21…0x7E — any
password, none is compared; a line with a second space (the request line of a browser) is refused.

**1.7 — who may send a request (S3 2.20 §9.5.2).** On every route in every state, before the login: a request with an `Origin`
header that is not `http://` + a name or an address of the module — 403; a request with a `Host` header that is not `dpos-esp`,
`dpos-esp.local`, the module's own `dpos-esp-xxxx[.local]`, `dpos-esp-<number>[.local]`, `dpos-esp` with `.lan`, `.home`, `.internal`, `.localdomain` or `.home.arpa`, or an address the module has at that moment (optionally with a port) — 403. A request without these headers is
served: PC programs send no `Origin`.

| request | what it does |
|---|---|
| `GET /api/setup` (1.6; `NEVER SET UP` only, no login) | `{"state":"never_set_up","version":"…","ap":"DPOS-SETUP-XXXX","ap_auth":"wpa2_wpa3","ap_after":"DPOS-ESP-XXXX","host":"dpos-esp-xxxx.local"}` (`ap_after`, 1.7 — the name of the access point after the setup; `host` — the module's own mDNS name) — nothing else: no passwords, no line state. `ap_auth` — the security mode of the setup network in force: `wpa2_wpa3` (asked for first), `wpa2` (the driver did not take the mixed mode: one more try with plain WPA2, in `NEVER SET UP` only), `none` (no access point). Never an open network |
| `POST /api/setup` `{"admin_pass","ap_pass"[,"ssid","pass"]}` (1.6; 1.7 — optional passwords and the home network; `NEVER SET UP` only, no login) | first setup. Both passwords must be named; **an empty string is the choice "no password"** (admin: no login; access point: open). When given: admin 1…63 bytes 0x21…0x7E, access point 8…63 bytes 0x20…0x7E. `ssid` (1…32 bytes of UTF-8 text without control characters) and `pass` (empty or 8…64 printable bytes) — the home network; `pass` without `ssid` — 400. Writes, in this order: the access-point choice (`espcfg/ap_pass` or `ap_none`), `wifi/pass`, the login choice (`espcfg/admin_pass` or `admin_none` — the commit point), `wifi/ssid`; then replies `200 {"result":"saved","home":"saved"\|"none"\|"not_saved","ap":"DPOS-ESP-XXXX","ap_open":…,"login":…,"host":"dpos-esp-xxxx.local","ap_ip":"192.168.4.1"}` (no password; `host` — the module's own mDNS name, the XXXX of its access point) and restarts the module (as `/api/reboot`: after an FPGA load and the key release). `"home":"not_saved"` — only the last write failed: the module is set up without a home network. `400` + the rule that refused (never the value); `403` — foreign `Origin` or `Host`; `409` — FPGA load, firmware on trial or being received, or another settings operation in progress; `500` — NVS write error before the commit point (state stays `NEVER SET UP`, repeat). Also `409` when a login choice is already stored (set by the processor with frame 11 `op` 2, 4 since the start) or its keys cannot be read: restart the module. Body ≤ 512 bytes (256 before 1.7), one flat JSON object, received whole within 5 s (else 400) before anything is held; the body is wiped after parsing |
| `GET /` (`SET UP`) | the page of the module; without a session and without the password — the module's login page (200, one field). A module without a password: the page at once |
| `POST /api/login` `{"pass"}` (1.7, return 2; `SET UP`) | the right password opens a session: `Set-Cookie: dpos_s=<32 hex>; Path=/; HttpOnly; SameSite=Strict`, `200 {"result":"ok"}`. Wrong — `401`; within 1 s after a wrong one — `429` (nothing is judged); foreign `Origin`/`Host` — `403`; a module without a password — `200 {"result":"open"}`. At most 4 sessions, the oldest gives way; memory only |
| `POST /api/logout` (1.7, return 2) | closes the session of the cookie sent with the request |
| every route of `SET UP` | let in by the session cookie, or by `Authorization: Basic` whose password is the admin password — **the user name is not looked at**. Refusal: `401`, **without `WWW-Authenticate`** |
| `GET /api/setup/scan` (1.7; `NEVER SET UP` only, no login) | networks in reach for the first-setup page: `{"state":"scanning"\|"done"\|"busy","age_s":N,"hidden":N,"odd":N,"nets":[{"ssid":"…","rssi":-60,"lock":true},…]}`. Never waits: the first request starts a search (`scanning`), the list comes with a later request (`done`). One search at a time; a new one not earlier than 5 s after the previous one ended; a search is stopped after 15 s; none during an FPGA load, a module update or with the install flag set (`busy`, with the last list). At most 16 networks — the strongest, one entry per name, sorted by signal; reply ≤ 2 KB. `hidden` — names that are empty; `odd` — names that are not well-formed UTF-8 or hold a control character: counted, not listed. `"` and `\\` in a name are escaped. `age_s` — seconds since the list was taken (−1 — none yet). `403` — foreign `Origin` or `Host` |
| `POST /api/passwords` `{"admin_pass"?,"ap_pass"?}` (1.6; `SET UP`, login if one is set) | set, change or — **1.7: with an empty string — remove** one or both passwords; rules as for `/api/setup`. Writes only the named choice (the new key, then the erase of the other key of the pair), the access point first; `200 {"result":"saved","restart_needed":true}` — **in force after a module restart**, the handler does not restart; `400`, `409`, `500` as above; `409` also after a reset by frame 11 `op` 5 that still waits for its restart (as `/api/wifi` then) |
| `POST /update?crc=XXXXXXXX[&ver=…]` (body — the image) | **receive only** into the second partition: the same checks and codes as "start" + pieces (source HTTP); result — `READY`, reply is the state JSON. Without `crc` — 400. The module does not restart |
| `POST /api/ota/apply?len=N&crc=XXXXXXXX` | apply under the exception of §3; otherwise 409 `NEED_DEVICE` |
| `POST /api/ota/cancel` | cancel |
| `GET /api/ota/state` | state (JSON, fields as in the DSU1 reply) |
| `POST /api/ota/confirm` | confirm (as in 0.13.11) |
| `GET /api/status` | added objects `upd` (DSU1 fields, including `link_up`), `cfg` (DSC1 fields, no passwords; since 1.5 — `ap_pass_active`, `protected`; since 1.6 — `admin_set`, `setup_state`: `never_set_up`/`locked`/`set_up`; since 1.7 — `admin_none`, `ap_none`: the stored choices "no login", "open access point"), `upd_stack` (stack headroom of the `spilink` and `upd_run` tasks, bytes) and the number `http_uri_failed` (1.1); since 1.5 (M1-B) — object `net`: `mode` (`home`/`ap`/`temp`/`none`), `ssid` (network of the mode; on the access point without a network — the access point name), `ip`, `rssi`, `connected`, `home_configured`, `home_ssid` (of the working network), `home_seen`, `protected`, `protected_what` (`update`/`fpga`/`install`), `install`, since 1.7 `home_fail` (`""`/`not_found`/`password`/`refused`/`other` — why the last attempt to join the home network failed) and `home_fail_reason` (the IDF reason code, 0 — none), counters `refused`, `ap_ups`, `temp_back`, `ap_refused`, `legacy_erased`; in `ap` — `ok`, `pass_from` (`settings`; since 1.6 `none` — no stored access-point password, no access point; `build` no longer exists), since 1.7 `open` (the access point is configured without a password, by the stored choice); `slot`, `ssid2` removed from `sta` |
| `POST /api/button/release` (1.5, M1-A) | "release the key" over HTTP (S3 §5.4 item 4): like frame 10 `op` 6 — unconditionally, at any moment. The control password is required (401). Reply `{"released": 0/1 (whether it was pressed), "instrument_on": RESET}` |
| `POST /api/button?ms=0` | the same "release the key" (as in 0.13.11), but with the JTAG flag busy (configuration load, JTAG read, `/api/fpga/status`, key check before a restart) — 409 without action (old behaviour); `/api/button/release` works during a load too |
| `POST /api/button?ms=N` (1 … 600 000) | press for N ms — the requester's command to switch the device on or off (safety rules items 13, 19), a timer releases it after N ms (as in 0.13.11). **1.5 (M1-A):** with the key pressed as a hold — 409 (the timer would release the hold without rule 5.3); the press goes under the JTAG flag — during a configuration load and while a restart checks the key — 409 |
| `POST /api/button?hold=1` (1.5, M1-A) | press **as a hold** for the direct PC path (S3 §5.5): only with RESET = 1 and FPGA IDCODE 0x1100481B (otherwise 409, the key is not pressed). No time limit; released by rule 5.3 at the end of `POST /api/fpga/load` (pin 6 = 1), by the "release the key" command, or by RESET = 0 for longer than 5 s in a row. Reply `{"ms": -1, "hold": 1, …}` |
| `POST /api/fpga/load` | with the key pressed "for N ms" (`/api/button?ms=N`) — **409** without touching the FPGA (1.5, return 1 of M1-S: the timer would release the key without rule 5.3; first `/api/button/release` or `?hold=1`); the reply gains `key_held` (1.5, M1-A): the key is pressed after the load (hold, pin 6 does not hold the power — the PC decides) |
| `GET /api/status` (1.5, M1-A) | `button_ms_left` = −1 during a hold; object `key`: `hold`, counters `rule_released` / `rule_kept` (rule 5.3 released / kept), `rule_torn` (rule read not counted — RESET edge or a JTAG operation not issued; return 1 of M1-S), `cmd_released` (command), `off_released` (RESET = 0 > 5 s), `restart_wait` (a restart or rollback waited for the key; since 1.5 there is no restart for lack of a network — C3); last rule 5.3 read — `last_idcode_ok`, `last_pin6`, `last_ctl6` (−1 — none) |
| `POST /api/wifi` `{ssid, pass}` (1.5, M1-B) | set the home network and switch to it (reply before the switch); C3 count restarts; C7 — `409 busy: …`; password — empty or 8…64 printable characters |
| `POST /api/wifi/temp` `{ssid, pass}` (1.5, M1-B) | temporary network (C5): RAM only, not stored; a module restart — home network again; lost for 60 s — back to the home network; C7 — 409 |
| `POST /api/wifi/home` (1.5, M1-B) | back to the home network from the temporary one; C7 — 409 |
| `POST /api/forget` | forget the home network (the whole `wifi` namespace); access point — per C3; since 1.5 during C7 — 409; since 1.6 `/api/wifi` and `/api/forget` also answer 409 while a frame 11 from the processor is changing the settings (one settings operation at a time; frame 11 `op` 1–5 in turn gets `BUSY_OTHER` (2) while an HTTP settings request is in progress) |
| `POST /api/install?on=1\|0` (1.5, M1-B) | the "install in progress" flag (S3 2.16 §6.2): set (`on=1`) and cleared (`on=0`) only by the PC; **never clears itself**; lives only in the module's memory — lost on a module restart (including sleep after the device is switched off), not written to NVS. Reply JSON `install`, `protected`, `protected_what` |
| `POST /api/wifi/use` | **removed in 1.5** (M1-B) (second network of 0.12.0…0.14.3, C8) — 404 |

The HTTP receive is time-limited (1.1): 60 s without data or 10 minutes in total — `TIMEOUT` (500), partition not selected.

Difference from 0.13.11: there `POST /update` selected the partition at once and restarted the module. Since M0 — two steps: receive, then
"apply" (by frame 10 from the processor or under the HTTP exception).

## 6. "State" reply (frame 5): line block `DLN1` (M0-A, Lin-5; added in merge M0-S)

Bytes 0…51 — as in 0.13.11 (`DSS1` 0…35, `DST1` 36…51). Further (`main/lines.c ln_sl_status`) ✅:

| bytes | field |
|---|---|
| 52…55 | `DLN1` (0x314e4c44) |
| 56…59 | levels of the lines to the device (GPIO_IN), mask by GPIO number (`main/pins.h`) |
| 60…63 | output-enable register for the lines to the device (including the key) |
| 64…67 | pull-ups |
| 68…71 | pull-downs (allowed on TCK and the key) |
| 72…75 | counter "line active without a command" since start |
| 76…79 | CRC-32 of bytes 56…75 |

The processor reads the frame 5 reply at least 80 bytes long. The same is in `/api/status` — object `lines` (also `jtag_off`, `jtag_cut`,
`jtag_isr` — how many times the RESET interrupt turned the JTAG outputs off by itself, M0-S).

## 7. Frame 8 (configuration load, `main/fpgaspi.c`): field `key_ms` and the key (1.5, M1-A; S3 §5.2–§5.4, Ch-007)

The layout of frame 8 (`u32 op, u32 crc, u32 usercode, u32 key_ms`) and of the `DSF1` reply (52 bytes) **does not change**.

- LOAD (op 2) with the key pressed "for N ms" over HTTP (`/api/button?ms=N`) — refusal `FS_E_BUSY` (11), the FPGA is not touched (1.5, return 1 of
  M1-S): the press timer would release the key without rule 5.3. A hold key (earlier failed load, `hold=1`) does not block LOAD.
- **`key_ms` (offset 12) is not read by the module** and does not set a key deadline: the module has no deadline of its own (S3 §5.4 item 2, Lin-4).
  The field stays in the layout for compatibility: loader 2.2.0 sends 60 000 (`AE_KEY_MS`), module 0.14.3 released
  the key by it (#114). The requester should send 0; any value acts the same. Removing the field from the loader — cycle K8 (Ch-007 §6).
- During a load the key is pressed **as a hold** (no timer). At the end of the load — successful or not — the module releases it
  **only by rule 5.3**: over JTAG with RESET = 1 the IDCODE 0x1100481B and SAMPLE were read, FPGA pin 6 is an output (control
  cell, chain bit 6, = 0) at level 1 (bit 7) — the configuration holds the power (BSDL `gw1n_9c_eq176`; FPGA pin map §5).
  Otherwise the key stays pressed and the requester decides (S3 §5.4): repeat the load (frames 7/8 are accepted with the key pressed too)
  or "release the key" (frame 10 `op` 6).
- RESET = 0 during a load (≥ 2 ms) **aborts the load** (JTAG is not driven to the FPGA, Lin-7) but does not release the key: the key
  is released only if RESET = 0 holds for **5 s in a row** (intentional power-off, exception of S3 §5.3); a reset pulse
  (100 ms) and noise do not release the key. Before 0.14.3 the key was released after 2 ms.
- `DSF1` reply (as before, S8 §5.3.5): word 2 — state (5 `DONE`, 6 `FAILED`), word 6 — code, **word 10 — stock configuration
  restored** (1 — after a failure after erasing, the stock one came up: Done = 1, Edit = 0), **word 11 — key pressed**. Word 11
  is set before the `DONE`/`FAILED` reply: with `DONE` and a configuration holding pin 6 — 0 (#44); 1 with `DONE` — the configuration loaded but
  does not hold pin 6; 1 with `FAILED` — the key holds the power until the requester decides.
- While the key is pressed (in any way), a module restart (`/api/reboot`, frame 10 `op` 2 "apply", `op` 5) and a rollback of unconfirmed
  firmware wait for its release (since 1.5 there is no restart for lack of a network — S3 C3) (`op` 5 replies `BUSY_FPGA`, as in 1.3); sleep with the device off —
  after the release by RESET = 0 > 5 s. A module crash releases the key (residual case S3 §5.7).

## Log
- 1.0 (2026-11-26) — first layout.
- 1.1 (2026-11-26) — after review M0-B: "processor not answering" counts only while the SPI channel is listening and since its start (S-1),
  bit 7 of the DSU1 flags, `link_up`; types 4 and 6 clear the condition; time limit of the HTTP receive; `upd_stack`, `http_uri_failed`.
  The byte layout of frames 9–11 and replies did not change (bit 7 was zero).
- 1.2 (2026-11-26, merge M0-S) — erase per sector as separate operations (§0); `DLN1` block of the "state" reply (§6).
  The byte layout of frames 9–11 and replies did not change.
- 1.3 (2026-11-27, M0.2-A, firmware 0.14.3) — frame 10 `op` 5 "module restart" (S3 §9.2, #85); reply window deadline
  1 000 ms from the end of the frame transfer (§0; #89, #106). The byte layout of the other operations and replies did not change.
- 1.5 (2026-11-27, merge M1-S, firmware 0.15.0) — both 1.4 edits (they existed only in branches `mcpscope/M1-a`, `mcpscope/M1-b`; main
  never had revision 1.4):
  - M1-A: frame 10 `op` 6 "release the key" (S3 §5.4 item 4, Ch-007; §2); frame 8: `key_ms` not read, the key is a hold released by rule 5.3 (§7);
    HTTP: `/api/button/release`, `/api/button?hold=1`, `key_held` in `/api/fpga/load`, object `key` in `/api/status` (§5);
  - M1-B (network C1–C8): `DSC1` reply: word 7 — network mode instead of the 0.13.11 network number, flag 6 — protected operation instead of "second
    network set", flag 2 — in effect (always 0 before), word 6 — access point address when the module is not on a network; HTTP §5 — `/api/wifi/temp`,
    `/api/wifi/home`, `/api/install`, object `net`; `/api/wifi/use` removed;
  - merge: the "install in progress" flag never clears itself (S3 2.16 §6.2; in branch M1-B it cleared after 300 s, field `expires_s` removed);
  - merge: there is no restart for lack of a network (C3) — "a restart for lack of a network waits for the key" removed from §5 (`restart_wait`) and §7.
  - return 1 of M1-S (pin review): `/api/fpga/load` — 409, frame 8 LOAD — `FS_E_BUSY` while the key is pressed "for N ms"; `/api/fpga/status` reads
    JTAG under the JTAG flag (busy — 409); `key.rule_torn` in `/api/status` (rule 5.3 read not counted: RESET edge or a JTAG
    operation not issued between IDCODE and the end of SAMPLE).
  The byte layout of frames and replies, except `op` 6, did not change.
- 1.6 (2026-12-25, T8 task A0/A1, firmware 0.16.0; change note Ч-049, S3 2.18 §9.5.1) — frame 11: `op` 4 "set the admin password"
  (layout of `op` 2), `op` 5 "reset to `NEVER SET UP`"; `op` 1 refused with `STATE` in `NEVER SET UP`; rules for the passwords of `op` 2 and 4;
  `DSC1` flags 7, 8, 9; `cfg.admin_set`, `cfg.setup_state` in the status. No password comes from the build any more.
  The byte layout of frames 9–11 and the reply lengths (`DSU1` 144, `DSC1` 72) did not change (bits 7–9 were zero).
  Return 2 of A2: frame 10 `op` 3 (confirm) answers `STATE` (11) when the module is `LOCKED`; frame 11 `op` 1 and `op` 4 (without a stored
  access-point password) answer `STATE` after `op` 5 until the restart; a key that cannot be read at start gives `LOCKED`.
  Task A2: the HTTP routes of the first setup and of the password change (`/api/setup`, `/api/passwords`), the routes by state and
  `ap.pass_from` — §5; one settings operation at a time, frame 11 `op` 1–5 may answer `BUSY_OTHER` (2) — §4.
- 1.7 (2026-12-25, firmware 0.16.0; change note Ч-049 §7, S3 2.20 §9.5.2; project decisions 2026-12-25) — first setup in one pass, the
  user chooses the protection. Frame 11: no byte changed; `op` 2, 4 no longer refuse the published password or a password equal to the
  other one; `pass_len` 0 stays `BAD_ARG` ("no password" is chosen over HTTP only); `op` 2, 4 erase the stored choice "none"; `op` 5 erases
  the two new keys; `DSC1` flags 10, 11 (were zero). HTTP: `POST /api/setup` with empty passwords and an optional home network, its
  reply; `GET /api/setup/scan`; `POST /api/passwords` removes a password; `Origin` / `Host` check on every route; port 5350 without a
  login; `cfg.admin_none`, `cfg.ap_none`, `net.home_fail`, `net.home_fail_reason`, `ap.open` in the status.
