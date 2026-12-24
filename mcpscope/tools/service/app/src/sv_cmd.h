/* USB commands of the app "Service".  This header is the contract with the PC program (mcpscope/tools/service/pc).
 *
 * Link: the DPOS-PC frames of host/dposlib/proto.py over the bulk endpoints of the USB controller, protocol major 2 (a
 * major-1 request is answered E_VERSION, detail 2, and the client switches by itself).  Payloads of requests are little-endian.
 * USB is on only while the screen shows "Copy to PC" and the battery is at 20 % or more.
 *
 * Commands (every other code: E_UNKNOWN_CMD; there is no memory, register, file or write command):
 *
 * PING 0x0001          payload echoed (proto.c).
 * GET_LINK_STATS 0x0004  as usual (proto.c).
 * GET_INFO 0x0002      host proto.Info, 64 bytes: caps = 1 << 15 (nor_read) only, max_resp_payload = 65536,
 *                      plugin_build = "SERVICE", screen 1022 x 600.
 * NOR_READ 0x0F12      u32 address, u32 length; 1 <= length <= 65536, address + length <= flash "bytes" of SV_INFO
 *                      (as client.nor_read; the default size of client.nor_read is 2 MB, so pass n for other chips).
 *                      Answer: exactly `length` bytes.  E_BAD_LEN: payload not 8 bytes; E_RANGE: outside the limits;
 *                      E_BUSY: the device is using the flash or the disk; E_STATE: the flash cannot be read
 *                      (no chip size, or the bus is not free).
 * SV_INFO 0x0F30       no payload.  Answer: JSON object, ASCII, no terminator:
 *                        {"app":"Service","app_version":"1.0","level":2,
 *                         "firmware":"2025-06-19",            "unknown" for a build not in the list
 *                         "firmware_ok":true,                  false: check failed; null: not checked
 *                         "loader":"2.6.0",                    "" if the loader left no version
 *                         "flash":{"jedec":"ef4015","name":"Winbond W25Q16JV",     name "" if unknown
 *                                  "bytes":2097152,"sfdp_bytes":2097152,"jedec_bytes":2097152,"wrap_bytes":2097152,
 *                                  "undetermined":false,"incomplete":false,"silent":false},   0 bytes: not known
 *                         "battery_pct":82,"charging":false,"wifi":null}            wifi: version text, null: no module
 *                      The CPU serial number is in neither SV_INFO nor SV_REPORT.
 * SV_REPORT 0x0F31     no payload.  Answer: the SV_INFO object with one more member:
 *                        "checks":[{"name":"Firmware","result":"ok","detail":""}, ...]   always 7, in screen order
 *                      result: "ok", "fail", "not_installed", "not_run".  detail: free ASCII text, may be "".
 * SV_RESULT 0x0F32     u8 result: 0 = the backup is good, 1 = it has errors (the PC puts the reason into its text file).
 *                      The device shows "Backup complete" or "Backup has errors".  Answer empty.  E_BAD_LEN: not 1 byte;
 *                      E_BAD_ARG: a value above 1; E_STATE: the screen is not waiting for or doing a copy.
 *
 * Order the PC should use: SV_INFO, NOR_READ over 0 .. flash bytes, again over 0 .. flash bytes (the screen shows
 * "Verifying" once the address goes back), a third pass over differing places if any, SV_RESULT. */
#ifndef SV_CMD_H
#define SV_CMD_H
#include <stdint.h>

#define SV_C_INFO      0x0F30
#define SV_C_REPORT    0x0F31
#define SV_C_RESULT    0x0F32
#define SV_C_NOR_READ  0x0F12
#define SV_CAP_NOR_READ (1u << 15)
#define SV_NOR_CHUNK   65536u

#endif
